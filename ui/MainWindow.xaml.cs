using System.Collections.ObjectModel;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Windowing;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage;
using Windows.Storage.Pickers;
using Windows.Graphics;
using Windows.System;

namespace Wallpaper.UI;

internal sealed record SourceEntry
{
    public string Path { get; init; } = "";
    public bool IsFolder { get; init; }
    public bool IsAvailable { get; init; }
    public bool IsExcluded { get; init; }
    public string Glyph => IsFolder ? "\uE8B7" : VideoItem.IsImagePath(Path) ? "\uEB9F" : "\uE714";
    public string KindLabel => IsExcluded ? (VideoItem.IsImagePath(Path) ? "已排除图片" : "已排除视频") :
        IsFolder ? "文件夹" : VideoItem.IsImagePath(Path) ? "单个图片" : "单个视频";
    public string Detail { get; init; } = "";
    public string OpenButtonText => IsFolder ? "打开" : "打开所在位置";
    public string ActionButtonText => IsExcluded ? "恢复" : "移除";
    public bool CanOpen => IsAvailable && !IsExcluded;
    public Visibility RelocateVisibility => IsFolder && !IsAvailable && !IsExcluded ? Visibility.Visible : Visibility.Collapsed;
    public Visibility OpenVisibility => IsExcluded ? Visibility.Collapsed : Visibility.Visible;
}

public sealed partial class MainWindow : Window
{
    private readonly CoreClient core;
    private readonly List<VideoItem> library = [];
    private readonly ObservableCollection<VideoItem> images = [];
    private readonly ObservableCollection<VideoItem> videos = [];
    private readonly ObservableCollection<SourceEntry> imageSources = [];
    private readonly ObservableCollection<SourceEntry> videoSources = [];
    private readonly ObservableCollection<SourceEntry> emptyFolderSources = [];
    private readonly ObservableCollection<SourceEntry> excludedSources = [];
    private static readonly TimeSpan IdlePollInterval = TimeSpan.FromSeconds(1);
    private static readonly TimeSpan PendingPollInterval = TimeSpan.FromMilliseconds(100);
    private readonly DispatcherTimer timer = new() { Interval = IdlePollInterval };
    private readonly DispatcherTimer volumeCommitTimer = new() { Interval = TimeSpan.FromMilliseconds(200) };
    private readonly DispatcherTimer importDismissTimer = new();
    private readonly bool isTest;
    private CoreState state = new();
    private bool updating, refreshing, closing, pausedByMinimize, draggingVolume, volumeCommitInFlight, coreDisconnected;
    private bool showingCoreError, errorVideoMissing, initialRescanAttempted, autoRescanning, metadataScanRunning;
    private int consecutiveReadFailures;
    private DateTimeOffset lastAutoRescanAt = DateTimeOffset.MinValue;
    private DateTimeOffset lastVolumeInputAt = DateTimeOffset.MinValue;
    private static readonly TimeSpan AutoRescanCooldown = TimeSpan.FromSeconds(2);
    private static readonly TimeSpan VolumeSyncGrace = TimeSpan.FromMilliseconds(450);
    private string pendingVolumePath = "";
    private int pendingVolumeValue = 100;
    private string errorVideo = "", dismissedErrorMessage = "";
    private Action? importAction;
    private readonly ThumbnailWorkQueue thumbnailWork = new(2);
    private readonly CancellationTokenSource thumbnailLifetime = new();
    private readonly List<VideoItem> cachedThumbnails = [];
    private string thumbnailPath = "";
    private static readonly string[] VideoExtensions = [".mp4", ".m4v", ".mov", ".mkv", ".wmv", ".avi", ".webm"];
    private const int DefaultWindowWidth = 1160, DefaultWindowHeight = 800, MaxCachedThumbnails = 36;
    private const int MinWindowWidth = 760, MinWindowHeight = 560;
    public string VersionLabel => CoreClient.ExpectedVersion;

    internal MainWindow(UiTestOptions? test = null)
    {
        isTest = test is not null;
        InitializeComponent();
        AppWindow.SetIcon(Path.Combine(AppContext.BaseDirectory, "WinWallpaper.ico"));
        Root.AddHandler(UIElement.DragOverEvent, new DragEventHandler(Window_DragOver), handledEventsToo: true);
        Root.AddHandler(UIElement.DragLeaveEvent, new DragEventHandler(Window_DragLeave), handledEventsToo: true);
        Root.AddHandler(UIElement.DropEvent, new DragEventHandler(Window_Drop), handledEventsToo: true);
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(TitleBar);
        Root.ActualThemeChanged += (_, _) => UpdateCaptionColors();
        UpdateCaptionColors();
        var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
        var scale = ShellHelpers.GetWindowScale(hwnd);
        var area = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        var margin = (int)Math.Round(48 * scale);
        var width = Math.Min((int)Math.Round(DefaultWindowWidth * scale), Math.Max(480, area.Width - margin));
        var height = Math.Min((int)Math.Round(DefaultWindowHeight * scale), Math.Max(360, area.Height - margin));
        AppWindow.MoveAndResize(new RectInt32(area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2, width, height));
        if (AppWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.IsMaximizable = true;
            presenter.PreferredMinimumWidth = Math.Min((int)Math.Round(MinWindowWidth * scale), area.Width);
            presenter.PreferredMinimumHeight = Math.Min((int)Math.Round(MinWindowHeight * scale), area.Height);
        }
        AppWindow.Changed += Window_Changed;
        Activated += Window_Activated;
        core = new CoreClient(test?.DataDirectory);
        ImagesGrid.ItemsSource = images;
        VideosGrid.ItemsSource = videos;
        ImageSourcesList.ItemsSource = imageSources;
        VideoSourcesList.ItemsSource = videoSources;
        EmptyFoldersList.ItemsSource = emptyFolderSources;
        ExcludedWallpapersList.ItemsSource = excludedSources;
        timer.Tick += async (_, _) => await RefreshAsync();
        volumeCommitTimer.Tick += async (_, _) => { volumeCommitTimer.Stop(); await CommitPendingVolumeAsync(finalCommit: false); };
        importDismissTimer.Tick += (_, _) =>
        {
            importDismissTimer.Stop();
            if (!closing) { ImportBar.IsOpen = false; UpdateNotificationHost(); }
        };
        if (test?.PackageOnly != true) Root.Loaded += async (_, _) =>
        {
            if (test is not null) { Title = "WinWallpaper · 界面测试"; await RunUiTestsAsync(test); }
            else
            {
                await RefreshAsync();
                if (!closing && !initialRescanAttempted && (state.Folders.Length > 0 || state.StandaloneFiles.Length > 0))
                {
                    initialRescanAttempted = true;
                    lastAutoRescanAt = DateTimeOffset.UtcNow;
                    try { ApplyState(await core.SendAsync("rescan-async")); }
                    catch (Exception) { /* Keep loaded state if initial rescan fails. */ }
                }
                if (!closing && !coreDisconnected) SyncPollingTimer();
            }
        };
        Closed += (_, _) =>
        {
            closing = true;
            pausedByMinimize = false;
            timer.Stop();
            volumeCommitTimer.Stop();
            importDismissTimer.Stop();
            thumbnailLifetime.Cancel();
            Application.Current.Exit();
        };
    }

    private bool IsWindowMinimized() =>
        AppWindow.Presenter is OverlappedPresenter { State: OverlappedPresenterState.Minimized };

    internal static TimeSpan ResolvePollInterval(CoreState next) =>
        next.PendingVideo.Length > 0 && !next.ResourcesReleased ? PendingPollInterval : IdlePollInterval;

    private void SyncPollingTimer()
    {
        if (isTest || closing || coreDisconnected) return;
        if (IsWindowMinimized())
        {
            pausedByMinimize = true;
            timer.Stop();
            return;
        }
        pausedByMinimize = false;
        var desired = ResolvePollInterval(state);
        if (timer.Interval != desired)
        {
            timer.Stop();
            timer.Interval = desired;
            timer.Start();
        }
        else if (!timer.IsEnabled)
        {
            timer.Start();
        }
    }

    private void Window_Changed(AppWindow sender, AppWindowChangedEventArgs args)
    {
        if (closing || isTest || (!args.DidPresenterChange && !args.DidSizeChange && !args.DidVisibilityChange)) return;
        var wasPaused = pausedByMinimize;
        SyncPollingTimer();
        if (wasPaused && !pausedByMinimize && !coreDisconnected) _ = RefreshAsync();
    }

    private void Window_Activated(object sender, WindowActivatedEventArgs args)
    {
        if (closing || isTest || args.WindowActivationState == WindowActivationState.Deactivated) return;
        var wasPaused = pausedByMinimize;
        SyncPollingTimer();
        if (!coreDisconnected)
        {
            if (wasPaused || state.PendingVideo.Length > 0) _ = RefreshAsync();
            if ((state.Folders.Length > 0 || state.StandaloneFiles.Length > 0) &&
                DateTimeOffset.UtcNow - lastAutoRescanAt >= AutoRescanCooldown)
                _ = AutoRescanAsync();
        }
    }

    private async Task AutoRescanAsync()
    {
        if (autoRescanning || repairingPaths || closing || isTest || coreDisconnected) return;
        autoRescanning = true;
        lastAutoRescanAt = DateTimeOffset.UtcNow;
        try
        {
            var next = await core.SendAsync("rescan-async");
            if (closing) return;
            ApplyState(next);
            _ = RefreshRecoveredThumbnailsAsync();
        }
        catch (Exception) { /* Background activation refresh is best-effort. */ }
        finally { autoRescanning = false; }
    }

    private async Task RefreshRecoveredThumbnailsAsync()
    {
        var candidates = library.Where(item => item.IsMissing).ToArray();
        if (candidates.Length == 0) return;
        try
        {
            var token = thumbnailLifetime.Token;
            var recovered = await Task.Run(() =>
                candidates.Where(item => !token.IsCancellationRequested && File.Exists(item.Path)).ToArray(), token);
            if (closing) return;
            foreach (var item in recovered)
                _ = LoadItemThumbnailAsync(item, force: true);
        }
        catch (OperationCanceledException) { }
    }

    private void UpdateCaptionColors()
    {
        var dark = Root.ActualTheme == ElementTheme.Dark;
        var foreground = dark ? Microsoft.UI.Colors.White : Microsoft.UI.Colors.Black;
        AppWindow.TitleBar.ButtonBackgroundColor = Microsoft.UI.Colors.Transparent;
        AppWindow.TitleBar.ButtonInactiveBackgroundColor = Microsoft.UI.Colors.Transparent;
        AppWindow.TitleBar.ButtonForegroundColor = foreground;
        AppWindow.TitleBar.ButtonInactiveForegroundColor = dark ? Microsoft.UI.Colors.DarkGray : Microsoft.UI.Colors.Gray;
        AppWindow.TitleBar.ButtonHoverForegroundColor = foreground;
        AppWindow.TitleBar.ButtonHoverBackgroundColor = dark ? Windows.UI.Color.FromArgb(32, 255, 255, 255) : Windows.UI.Color.FromArgb(24, 0, 0, 0);
        AppWindow.TitleBar.ButtonPressedForegroundColor = foreground;
        AppWindow.TitleBar.ButtonPressedBackgroundColor = dark ? Windows.UI.Color.FromArgb(48, 255, 255, 255) : Windows.UI.Color.FromArgb(36, 0, 0, 0);
    }

    private async Task RefreshAsync()
    {
        if (refreshing || closing) return;
        refreshing = true;
        try
        {
            var next = await core.ReadAsync();
            consecutiveReadFailures = 0;
            if (coreDisconnected)
            {
                coreDisconnected = false;
                dismissedErrorMessage = "";
                if (!showingCoreError && next.Error.Length == 0) { ErrorBar.IsOpen = false; UpdateNotificationHost(); }
            }
            ApplyState(next);
        }
        catch (CoreDisconnectedException error)
        {
            pausedByMinimize = false;
            timer.Stop();
            coreDisconnected = true;
            if (error.Message != dismissedErrorMessage)
                ShowError(error.Message, disconnected: true);
        }
        catch (Exception error)
        {
            if (++consecutiveReadFailures >= 3 && error.Message != dismissedErrorMessage)
                ShowError(error.Message, disconnected: true);
        }
        finally { refreshing = false; }
    }

    private void ApplyState(CoreState next)
    {
        if (closing || ReferenceEquals(next, state)) return;
        var previous = state;
        state = next;
        updating = true;
        try
        {
            var hasPendingWallpaper = next.PendingVideo.Length != 0;
            var displayedWallpaper = hasPendingWallpaper ? next.PendingVideo : next.Active;
            CurrentTitle.Text = displayedWallpaper.Length == 0 ? "还没有设置壁纸" : Path.GetFileNameWithoutExtension(displayedWallpaper);
            PlaybackStatus.Text = hasPendingWallpaper && next.ResourcesReleased ? $"等待应用 · {next.Status}" : next.Status;
            bool displayingImage = VideoItem.IsImagePath(displayedWallpaper);
            bool hasWallpaper = displayedWallpaper.Length > 0;
            PauseButton.Visibility = displayingImage ? Visibility.Collapsed : Visibility.Visible;
            PauseButton.IsEnabled = next.Running && !displayingImage;
            StopButton.IsEnabled = next.Running;
            CurrentMenuButton.IsEnabled = hasWallpaper;
            CurrentVolumePanel.Visibility = hasWallpaper && !displayingImage ? Visibility.Visible : Visibility.Collapsed;
            CurrentMuteButton.IsEnabled = next.Running && hasWallpaper && !displayingImage;
            CurrentVolumeSlider.IsEnabled = next.Running && hasWallpaper && !displayingImage;
            if (!draggingVolume && !volumeCommitInFlight &&
                DateTimeOffset.UtcNow - lastVolumeInputAt >= VolumeSyncGrace)
            {
                var volume = Math.Clamp(next.Volume, 0, 100);
                CurrentVolumeSlider.Value = volume;
                UpdateVolumeReadout(next.Muted || next.MutedByOtherAudio, volume);
            }
            CurrentPlaceholder.Glyph = displayingImage ? "\uEB9F" : "\uE714";
            PauseLabel.Text = next.ManualPaused ? "恢复" : "暂停";
            PauseIcon.Glyph = next.ManualPaused ? "\uE768" : "\uE769";
            CoverageSelector.SelectedIndex = !next.PauseFullscreen ? 0 : next.ReleaseOnCover ? 2 : 1;
            MuteOtherAudioToggle.IsOn = next.MuteOnOtherAudio;
            StartupToggle.IsOn = next.Startup;
            var startupUpdateVisibility = next.StartupNeedsUpdate ? Visibility.Visible : Visibility.Collapsed;
            StartupUpdateButton.Visibility = startupUpdateVisibility;
            StartupUpdatePanel.Visibility = startupUpdateVisibility;
            if (next.LibraryTruncated > 0)
            {
                LibraryTruncatedBanner.Text = $"已达 {CoreClient.MaxVideos} 项上限，另有 {next.LibraryTruncated} 个文件夹壁纸未加载";
                LibraryTruncatedBanner.Visibility = Visibility.Visible;
            }
            else
            {
                LibraryTruncatedBanner.Visibility = Visibility.Collapsed;
            }
            if (next.Error != previous.Error || next.ErrorVideo != previous.ErrorVideo || next.ErrorVideoMissing != previous.ErrorVideoMissing)
            {
                dismissedErrorMessage = "";
                if (next.Error.Length > 0) ShowCoreError(next);
                else if (showingCoreError) { ErrorBar.IsOpen = false; UpdateNotificationHost(); }
            }
            var (libraryChanged, preferencesChanged) = UpdateLibraryItems(next);
            if (libraryChanged || (preferencesChanged && FilterSelector.SelectedIndex is 3 or 4)) UpdateLibraryView();
            else UpdateApplyButton();
            UpdateSourcesView(next);
            RepairPathsButton.IsEnabled = !repairingPaths &&
                (next.StandaloneFiles.Length > 0 || next.Videos.Length > 0 || next.Folders.Length > 0);
            if (!string.Equals(thumbnailPath, displayedWallpaper, StringComparison.OrdinalIgnoreCase))
            {
                thumbnailPath = displayedWallpaper;
                CurrentThumbnail.Source = null;
                CurrentPlaceholder.Visibility = Visibility.Visible;
                _ = UpdateCurrentThumbnailAsync();
            }
        }
        finally { updating = false; }
        SyncPollingTimer();
    }

    private (bool LibraryChanged, bool PreferencesChanged) UpdateLibraryItems(CoreState next)
    {
        var changed = false;
        var prefsChanged = false;
        if (library.Count != next.Videos.Length ||
            !library.Select(item => item.Path).SequenceEqual(next.Videos, StringComparer.OrdinalIgnoreCase))
        {
            var existing = library.ToDictionary(item => item.Path, StringComparer.OrdinalIgnoreCase);
            library.Clear();
            foreach (var path in next.Videos)
                library.Add(existing.GetValueOrDefault(path) ?? new VideoItem(path));
            var activeItems = library.ToHashSet();
            cachedThumbnails.RemoveAll(item => !activeItems.Contains(item));
            changed = true;
        }
        Dictionary<string, bool>? standaloneAvailability = null;
        if (next.StandaloneFiles.Length > 0 && next.StandaloneFileStates.Length == next.StandaloneFiles.Length)
        {
            standaloneAvailability = new Dictionary<string, bool>(next.StandaloneFiles.Length, StringComparer.OrdinalIgnoreCase);
            for (var i = 0; i < next.StandaloneFiles.Length; ++i)
                standaloneAvailability[next.StandaloneFiles[i]] = next.StandaloneFileStates[i];
        }
        var settings = next.VideoSettings;
        for (var index = 0; index < library.Count; ++index)
        {
            var item = library[index];
            var prevMuted = item.Muted;
            var prevVolume = item.Volume;
            var prevMissing = item.IsMissing;
            item.SetPreferences(index < settings.Length ? settings[index] : new WallpaperPreferences());
            if (standaloneAvailability is not null && standaloneAvailability.TryGetValue(item.Path, out var available))
                item.ApplyKnownAvailability(available);
            if (prevMuted != item.Muted || prevVolume != item.Volume || prevMissing != item.IsMissing)
                prefsChanged = true;
            item.SetActive(string.Equals(item.Path, next.Active, StringComparison.OrdinalIgnoreCase));
            var isPending = next.PendingVideo.Length > 0 &&
                string.Equals(item.Path, next.PendingVideo, StringComparison.OrdinalIgnoreCase);
            item.SetPending(isPending, next.ResourcesReleased);
        }
        return (changed, prefsChanged);
    }

    private void UpdateSourcesView(CoreState next)
    {
        var nextImageSources = new List<SourceEntry>();
        var nextVideoSources = new List<SourceEntry>();
        var nextEmptyFolders = new List<SourceEntry>();
        var nextExcluded = new List<SourceEntry>();
        foreach (var folder in next.Folders)
        {
            if (!folder.Available || (folder.ImageCount == 0 && folder.VideoCount == 0))
            {
                nextEmptyFolders.Add(new SourceEntry
                {
                    Path = folder.Path,
                    IsFolder = true,
                    IsAvailable = folder.Available,
                    Detail = folder.Available ? "未发现图片或视频" : "目录不可用"
                });
                continue;
            }
            if (folder.ImageCount > 0)
            {
                nextImageSources.Add(new SourceEntry
                {
                    Path = folder.Path,
                    IsFolder = true,
                    IsAvailable = folder.Available,
                    Detail = $"{folder.ImageCount} 张图片"
                });
            }
            if (folder.VideoCount > 0)
            {
                nextVideoSources.Add(new SourceEntry
                {
                    Path = folder.Path,
                    IsFolder = true,
                    IsAvailable = folder.Available,
                    Detail = $"{folder.VideoCount} 个视频"
                });
            }
        }
        for (var i = 0; i < next.StandaloneFiles.Length; ++i)
        {
            var file = next.StandaloneFiles[i];
            var available = i < next.StandaloneFileStates.Length ? next.StandaloneFileStates[i] : true;
            var entry = new SourceEntry
            {
                Path = file,
                IsFolder = false,
                IsAvailable = available,
                Detail = available ? Path.GetExtension(file).TrimStart('.').ToUpperInvariant() : "找不到原文件"
            };
            if (VideoItem.IsImagePath(file)) nextImageSources.Add(entry);
            else nextVideoSources.Add(entry);
        }
        foreach (var excludedPath in next.Excluded)
        {
            nextExcluded.Add(new SourceEntry
            {
                Path = excludedPath,
                IsFolder = false,
                IsAvailable = false,
                IsExcluded = true,
                Detail = Path.GetFileName(excludedPath)
            });
        }
        ReplaceCollection(imageSources, nextImageSources);
        ReplaceCollection(videoSources, nextVideoSources);
        ReplaceCollection(emptyFolderSources, nextEmptyFolders);
        ReplaceCollection(excludedSources, nextExcluded);
        ImageSourceCount.Text = $"{imageSources.Count} 项";
        VideoSourceCount.Text = $"{videoSources.Count} 项";
        ImageSourcesEmptyState.Visibility = imageSources.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        VideoSourcesEmptyState.Visibility = videoSources.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        EmptyFoldersCard.Visibility = emptyFolderSources.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        EmptyFolderCount.Text = $"{emptyFolderSources.Count} 项";
        ExcludedWallpapersCard.Visibility = excludedSources.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        ExcludedCount.Text = $"{excludedSources.Count} 项";
    }

    private static void ReplaceCollection<T>(ObservableCollection<T> target, List<T> source)
    {
        if (target.Count == source.Count && target.SequenceEqual(source)) return;
        target.Clear();
        foreach (var item in source) target.Add(item);
    }

    private void UpdateLibraryView()
    {
        var query = WallpaperSearch.Text.Trim();
        var filterIndex = FilterSelector?.SelectedIndex ?? 0;
        var sortIndex = SortSelector?.SelectedIndex ?? 0;
        var showImages = filterIndex is 0 or 1 or 4;
        var showVideos = filterIndex is 0 or 2 or 3 or 4;
        var filtering = query.Length > 0 || filterIndex != 0;

        int totalImages = 0, totalVideos = 0;
        var matchingImages = new List<VideoItem>();
        var matchingVideos = new List<VideoItem>();
        foreach (var item in library)
        {
            if (item.IsImage) ++totalImages;
            else ++totalVideos;
            if (!item.FileName.Contains(query, StringComparison.OrdinalIgnoreCase)) continue;
            if (filterIndex == 1 && !item.IsImage) continue;
            if (filterIndex == 2 && item.IsImage) continue;
            if (filterIndex == 3 && (item.IsImage || item.Muted || item.Volume <= 0)) continue;
            if (filterIndex == 4 && !item.IsMissing) continue;
            (item.IsImage ? matchingImages : matchingVideos).Add(item);
        }
        ApplySort(matchingImages, sortIndex);
        ApplySort(matchingVideos, sortIndex);

        ImagesSection.Visibility = showImages ? Visibility.Visible : Visibility.Collapsed;
        VideosSection.Visibility = showVideos ? Visibility.Visible : Visibility.Collapsed;
        if (!showImages) ImagesGrid.SelectedItem = null;
        if (!showVideos) VideosGrid.SelectedItem = null;

        UpdateLibrarySection(ImagesGrid, images, matchingImages, ImagesEmptyState, ImagesRow,
            !filtering ? "尚未导入图片" : filterIndex == 4 ? "没有缺失的图片" : "没有匹配的图片");
        UpdateLibrarySection(VideosGrid, videos, matchingVideos, EmptyState, VideosRow,
            !filtering ? "尚未导入视频" : filterIndex == 3 ? "没有开启声音的视频" : filterIndex == 4 ? "没有缺失的视频" : "没有匹配的视频");
        ImageCount.Text = !filtering ? $"{images.Count} 张图片" : $"{images.Count} / {totalImages} 张图片";
        VideoCount.Text = !filtering ? $"{videos.Count} 个视频" : $"{videos.Count} / {totalVideos} 个视频";
        UpdateSectionHeights();
        UpdateApplyButton();
        if (sortIndex is 2 or 3 || filterIndex == 4)
            _ = EnsureLibraryMetadataAsync();
    }

    private static void ApplySort(List<VideoItem> items, int sortIndex)
    {
        if (items.Count <= 1 || sortIndex == 0) return;
        switch (sortIndex)
        {
            case 1:
                items.Sort((a, b) => StringComparer.CurrentCultureIgnoreCase.Compare(a.FileName, b.FileName));
                break;
            case 2:
                items.Sort((a, b) =>
                {
                    var cmp = Nullable.Compare(b.FileSizeBytes, a.FileSizeBytes);
                    return cmp != 0 ? cmp : StringComparer.CurrentCultureIgnoreCase.Compare(a.FileName, b.FileName);
                });
                break;
            case 3:
                items.Sort((a, b) =>
                {
                    var cmp = Nullable.Compare(b.LastWriteTimeUtc, a.LastWriteTimeUtc);
                    return cmp != 0 ? cmp : StringComparer.CurrentCultureIgnoreCase.Compare(a.FileName, b.FileName);
                });
                break;
        }
    }

    private async Task EnsureLibraryMetadataAsync()
    {
        if (metadataScanRunning || closing) return;
        var pending = library.Where(item => !item.HasFileMetadata).ToArray();
        if (pending.Length == 0) return;
        metadataScanRunning = true;
        try
        {
            var token = thumbnailLifetime.Token;
            var probed = await Task.Run(() =>
            {
                var results = new List<(VideoItem Item, bool Exists, long Size, DateTime Modified)>(pending.Length);
                foreach (var item in pending)
                {
                    if (token.IsCancellationRequested) break;
                    try
                    {
                        var info = new FileInfo(item.Path);
                        if (info.Exists) results.Add((item, true, Math.Max(0L, info.Length), info.LastWriteTimeUtc));
                        else results.Add((item, false, 0L, default));
                    }
                    catch (Exception) { results.Add((item, false, 0L, default)); }
                }
                return results;
            }, token);
            if (closing || probed.Count == 0) return;
            foreach (var (item, exists, size, modified) in probed)
                item.ApplyFileMetadata(exists, size, modified);
            if ((SortSelector?.SelectedIndex ?? 0) is 2 or 3 || (FilterSelector?.SelectedIndex ?? 0) == 4)
                UpdateLibraryView();
        }
        catch (OperationCanceledException) { }
        finally { metadataScanRunning = false; }
    }

    private void FilterSort_SelectionChanged(object sender, SelectionChangedEventArgs args)
    {
        if (closing || ImagesGrid is null || VideosGrid is null) return;
        var wasUpdating = updating;
        updating = true;
        try { UpdateLibraryView(); }
        finally { updating = wasUpdating; }
        _ = LoadThumbnailsAsync();
    }

    private void LibrarySectionsGrid_SizeChanged(object sender, SizeChangedEventArgs args)
    {
        if (!closing) UpdateSectionHeights();
    }

    private void UpdateSectionHeights()
    {
        var showImages = ImagesSection.Visibility == Visibility.Visible;
        var showVideos = VideosSection.Visibility == Visibility.Visible;
        var hasImages = showImages && images.Count > 0;
        var hasVideos = showVideos && videos.Count > 0;
        if (!showImages)
        {
            ImagesRow.Height = GridLength.Auto;
            VideosRow.Height = new GridLength(1, GridUnitType.Star);
            return;
        }
        if (!showVideos)
        {
            ImagesRow.Height = new GridLength(1, GridUnitType.Star);
            VideosRow.Height = GridLength.Auto;
            return;
        }
        if (!hasImages || !hasVideos)
        {
            ImagesRow.Height = hasImages ? new GridLength(1, GridUnitType.Star) : GridLength.Auto;
            VideosRow.Height = hasVideos ? new GridLength(1, GridUnitType.Star) : GridLength.Auto;
            return;
        }
        var width = LibrarySectionsGrid.ActualWidth;
        var height = LibrarySectionsGrid.ActualHeight;
        const double cardWidth = 254.0;
        const double singleRowHeight = 256.0;
        var columns = width > 0 ? Math.Max(1, (int)Math.Floor((width + 12) / cardWidth)) : 3;
        var imageRows = (int)Math.Ceiling((double)images.Count / columns);
        var videoRows = (int)Math.Ceiling((double)videos.Count / columns);
        if (height >= 460)
        {
            if (imageRows == 1 && videoRows > 1)
            {
                ImagesRow.Height = new GridLength(Math.Min(singleRowHeight, height * 0.45));
                VideosRow.Height = new GridLength(1, GridUnitType.Star);
                return;
            }
            if (videoRows == 1 && imageRows > 1)
            {
                ImagesRow.Height = new GridLength(1, GridUnitType.Star);
                VideosRow.Height = new GridLength(Math.Min(singleRowHeight, height * 0.45));
                return;
            }
        }
        ImagesRow.Height = new GridLength(Math.Clamp(imageRows, 1, 3), GridUnitType.Star);
        VideosRow.Height = new GridLength(Math.Clamp(videoRows, 1, 3), GridUnitType.Star);
    }

    private static void UpdateLibrarySection(GridView grid, ObservableCollection<VideoItem> items,
        List<VideoItem> matches, TextBlock emptyState, RowDefinition row, string emptyMessage)
    {
        if (!items.SequenceEqual(matches))
        {
            var selected = grid.SelectedItem as VideoItem;
            SyncCollection(items, matches);
            if (selected is not null)
                grid.SelectedItem = matches.Contains(selected) ? selected : null;
        }
        var isEmpty = matches.Count == 0;
        emptyState.Text = emptyMessage;
        emptyState.Visibility = isEmpty ? Visibility.Visible : Visibility.Collapsed;
        grid.Visibility = isEmpty ? Visibility.Collapsed : Visibility.Visible;
        row.Height = isEmpty ? GridLength.Auto : new GridLength(1, GridUnitType.Star);
    }

    internal static void SyncCollection<T>(ObservableCollection<T> items, IReadOnlyList<T> matches) where T : class
    {
        if (matches.Count == 0)
        {
            if (items.Count > 0) items.Clear();
            return;
        }
        if (items.Count == 0)
        {
            for (var i = 0; i < matches.Count; ++i) items.Add(matches[i]);
            return;
        }
        var retained = new HashSet<T>(matches);
        for (var i = items.Count - 1; i >= 0; --i)
        {
            if (!retained.Contains(items[i])) items.RemoveAt(i);
        }
        for (var i = 0; i < matches.Count; ++i)
        {
            var expected = matches[i];
            if (i < items.Count && ReferenceEquals(items[i], expected)) continue;
            var existingIndex = items.IndexOf(expected);
            if (existingIndex > i) items.Move(existingIndex, i);
            else items.Insert(i, expected);
        }
    }

    private void WallpaperSearch_TextChanged(AutoSuggestBox sender, AutoSuggestBoxTextChangedEventArgs args)
    {
        if (closing || ImagesGrid is null || VideosGrid is null) return;
        var wasUpdating = updating;
        updating = true;
        try { UpdateLibraryView(); }
        finally { updating = wasUpdating; }
    }

    private void SearchAccelerator_Invoked(KeyboardAccelerator sender, KeyboardAcceleratorInvokedEventArgs args)
    {
        if (PlaybackPage.Visibility == Visibility.Visible) Navigation.SelectedItem = Navigation.MenuItems[0];
        if (!WallpaperSearch.Focus(FocusState.Programmatic))
            DispatcherQueue.TryEnqueue(() => WallpaperSearch.Focus(FocusState.Programmatic));
        args.Handled = true;
    }

    private void EscapeAccelerator_Invoked(KeyboardAccelerator sender, KeyboardAcceleratorInvokedEventArgs args)
    {
        if (LibraryPage.Visibility != Visibility.Visible || WallpaperSearch.Text.Length == 0) return;
        WallpaperSearch.Text = "";
        args.Handled = true;
    }

    private async Task LoadThumbnailsAsync()
    {
        await Task.Yield();
        if (closing || LibraryPage.Visibility != Visibility.Visible) return;
        var pending = new List<Task>();
        AddVisibleThumbnails(ImagesGrid, images, pending);
        AddVisibleThumbnails(VideosGrid, videos, pending);
        await Task.WhenAll(pending);
    }

    private void AddVisibleThumbnails(GridView grid, ObservableCollection<VideoItem> items, List<Task> pending)
    {
        if (grid.Visibility != Visibility.Visible) return;
        if (grid.ItemsPanelRoot is null) grid.UpdateLayout();
        if (grid.ItemsPanelRoot is not ItemsWrapGrid panel || panel.FirstVisibleIndex < 0) return;
        for (var index = panel.FirstVisibleIndex; index <= panel.LastVisibleIndex && index < items.Count; ++index)
        {
            if (grid.ContainerFromIndex(index) is SelectorItem container)
                pending.Add(LoadItemThumbnailAsync(items[index], container));
        }
    }

    private void WallpaperGrid_Loaded(object sender, RoutedEventArgs args) => _ = LoadThumbnailsAsync();

    private void WallpaperGrid_ContainerContentChanging(ListViewBase sender, ContainerContentChangingEventArgs args)
    {
        if (closing || args.InRecycleQueue || args.Item is not VideoItem item) return;
        if (args.Phase == 0) args.RegisterUpdateCallback(1, WallpaperGrid_ContainerContentChanging);
        else _ = LoadItemThumbnailAsync(item, args.ItemContainer);
    }

    private async Task LoadItemThumbnailAsync(VideoItem item, SelectorItem? container = null, bool force = false)
    {
        try
        {
            await thumbnailWork.RunAsync(token => item.LoadThumbnailAsync(token, force), thumbnailLifetime.Token,
                () => !closing && (container is null ? library.Contains(item) :
                    LibraryPage.Visibility == Visibility.Visible && (item.IsImage ? images : videos).Contains(item) &&
                    ReferenceEquals(container.Content, item)));
            if (closing) return;
            if (item.Thumbnail is not null) TrackCachedThumbnail(item);
            if (!string.Equals(item.Path, thumbnailPath, StringComparison.OrdinalIgnoreCase)) return;
            CurrentThumbnail.Source = item.Thumbnail;
            CurrentPlaceholder.Visibility = item.Thumbnail is null ? Visibility.Visible : Visibility.Collapsed;
        }
        catch (OperationCanceledException) when (thumbnailLifetime.IsCancellationRequested) { }
        catch (Exception error) { ShowError(error.Message); }
    }

    private void TrackCachedThumbnail(VideoItem item)
    {
        cachedThumbnails.Remove(item);
        cachedThumbnails.Add(item);
        if (cachedThumbnails.Count <= MaxCachedThumbnails) return;
        for (var i = 0; i < cachedThumbnails.Count && cachedThumbnails.Count > MaxCachedThumbnails;)
        {
            var candidate = cachedThumbnails[i];
            if (string.Equals(candidate.Path, thumbnailPath, StringComparison.OrdinalIgnoreCase) || IsItemVisible(candidate))
            {
                ++i;
                continue;
            }
            candidate.EvictThumbnail();
            cachedThumbnails.RemoveAt(i);
        }
    }

    private bool IsItemVisible(VideoItem item)
    {
        if (LibraryPage.Visibility != Visibility.Visible) return false;
        var grid = item.IsImage ? ImagesGrid : VideosGrid;
        var list = item.IsImage ? images : videos;
        if (grid.Visibility != Visibility.Visible || grid.ItemsPanelRoot is not ItemsWrapGrid panel)
            return false;
        var first = panel.FirstCacheIndex >= 0 ? panel.FirstCacheIndex : panel.FirstVisibleIndex;
        var last = panel.LastCacheIndex >= 0 ? panel.LastCacheIndex : panel.LastVisibleIndex;
        if (first < 0 || last < first) return false;
        var index = list.IndexOf(item);
        return index >= first && index <= last;
    }

    private async Task UpdateCurrentThumbnailAsync()
    {
        var path = thumbnailPath;
        var item = FindItem(path);
        if (item is null) return;
        await LoadItemThumbnailAsync(item);
    }

    private async Task SendAsync(string command, params string[] arguments)
    {
        try
        {
            var next = await core.SendAsync(command, arguments);
            if (coreDisconnected)
            {
                coreDisconnected = false;
                dismissedErrorMessage = "";
                if (!showingCoreError && next.Error.Length == 0) { ErrorBar.IsOpen = false; UpdateNotificationHost(); }
            }
            ApplyState(next);
            SyncPollingTimer();
        }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }
    private void ShowCoreError(CoreState next, string? message = null) =>
        ShowError(message ?? next.Error, next.ErrorVideo, next.ErrorVideoMissing, fromCore: true);

    private void UpdateNotificationHost()
    {
        NotificationHost.Visibility = ErrorBar.IsOpen || ImportBar.IsOpen ? Visibility.Visible : Visibility.Collapsed;
    }

    private void ShowError(string message, string video = "", bool missing = false, bool fromCore = false, bool disconnected = false)
    {
        if (closing) return;
        showingCoreError = fromCore;
        errorVideo = video;
        errorVideoMissing = missing;
        ErrorBar.Title = video.Length == 0 ? "" : Path.GetFileName(video);
        ErrorBar.Message = message;
        if (disconnected)
        {
            ErrorActionButton.Visibility = Visibility.Visible;
            ErrorActionButton.Content = "重启核心";
        }
        else if (video.Length > 0)
        {
            ErrorActionButton.Visibility = Visibility.Visible;
            ErrorActionButton.Content = missing ? "重新定位" : "查看文件信息";
        }
        else
        {
            ErrorActionButton.Visibility = Visibility.Collapsed;
        }
        ErrorBar.IsOpen = true;
        UpdateNotificationHost();
    }

    private void ShowImportMessage(string title, string message, InfoBarSeverity severity,
        bool autoClose, string? actionText = null, Action? action = null, int seconds = 5)
    {
        if (closing) return;
        importDismissTimer.Stop();
        ImportBar.Title = title;
        ImportBar.Message = message;
        ImportBar.Severity = severity;
        importAction = action;
        if (!string.IsNullOrEmpty(actionText) && action is not null)
        {
            ImportActionButton.Content = actionText;
            ImportActionButton.Visibility = Visibility.Visible;
        }
        else
        {
            ImportActionButton.Visibility = Visibility.Collapsed;
        }
        ImportBar.IsOpen = true;
        UpdateNotificationHost();
        if (autoClose && !isTest)
        {
            importDismissTimer.Interval = TimeSpan.FromSeconds(seconds);
            importDismissTimer.Start();
        }
    }

    private void ErrorBar_Closed(InfoBar sender, InfoBarClosedEventArgs args)
    {
        if (args.Reason == InfoBarCloseReason.CloseButton && coreDisconnected)
            dismissedErrorMessage = sender.Message;
        UpdateNotificationHost();
    }

    private void ImportBar_Closed(InfoBar sender, InfoBarClosedEventArgs args)
    {
        importDismissTimer.Stop();
        importAction = null;
        UpdateNotificationHost();
    }

    private void ImportAction_Click(object sender, RoutedEventArgs args)
    {
        var action = importAction;
        importAction = null;
        importDismissTimer.Stop();
        ImportBar.IsOpen = false;
        UpdateNotificationHost();
        action?.Invoke();
    }

    private FileOpenPicker CreateWallpaperPicker(string? replacing = null)
    {
        var picker = new FileOpenPicker();
        WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
        if (replacing is null || VideoItem.IsImagePath(replacing))
            foreach (var type in VideoItem.SupportedImageExtensions) picker.FileTypeFilter.Add(type);
        if (replacing is null || !VideoItem.IsImagePath(replacing))
            foreach (var type in VideoExtensions) picker.FileTypeFilter.Add(type);
        return picker;
    }

    private async Task RelocateWallpaperAsync(string path)
    {
        var wasMissingError = errorVideoMissing && string.Equals(errorVideo, path, StringComparison.OrdinalIgnoreCase);
        var beforeVideos = state.Videos.ToHashSet(StringComparer.OrdinalIgnoreCase);
        try
        {
            lastAutoRescanAt = DateTimeOffset.UtcNow;
            var refreshed = await core.SendAsync("rescan");
            if (closing) return;
            ApplyState(refreshed);
            _ = RefreshRecoveredThumbnailsAsync();
        }
        catch (CoreCommandException error)
        {
            if (closing) return;
            ApplyState(error.State);
            ShowCoreError(error.State, error.Message);
            return;
        }
        catch (Exception error)
        {
            if (closing) return;
            ShowError(error.Message);
            return;
        }

        var existingItem = FindItem(path);
        if (existingItem is not null && File.Exists(path))
        {
            _ = LoadItemThumbnailAsync(existingItem, force: true);
            if (wasMissingError) await SendAsync("apply", path);
            else ShowImportMessage("已刷新壁纸路径", $"「{existingItem.Name}」已恢复可用。", InfoBarSeverity.Success, autoClose: true);
            return;
        }

        if (existingItem is null)
        {
            if (wasMissingError && state.Error.Length == 0)
            {
                ErrorBar.IsOpen = false;
                UpdateNotificationHost();
            }
            var sameKindAdded = state.Videos
                .Where(candidate => !beforeVideos.Contains(candidate) &&
                    VideoItem.IsImagePath(candidate) == VideoItem.IsImagePath(path))
                .ToArray();
            if (sameKindAdded.Length == 1)
            {
                var target = sameKindAdded[0];
                if (wasMissingError)
                {
                    await SendAsync("apply", target);
                    if (!closing && state.Error.Length == 0)
                        ShowImportMessage("已刷新并自动定位新路径", Path.GetFileName(target), InfoBarSeverity.Success, autoClose: true);
                }
                else
                {
                    ScrollToWallpaper(target);
                    ShowImportMessage("已刷新并自动定位新路径", Path.GetFileName(target), InfoBarSeverity.Success, autoClose: true);
                }
            }
            else
            {
                ShowImportMessage("已刷新壁纸库", "原路径已失效并已同步最新列表。", InfoBarSeverity.Informational, autoClose: true);
            }
            return;
        }

        var replacement = await CreateWallpaperPicker(path).PickSingleFileAsync();
        if (!closing && replacement is not null)
        {
            if (string.IsNullOrEmpty(replacement.Path)) ShowError("选定的文件不可用，请重新选择。", path, true);
            else await SendAsync("relocate", path, replacement.Path);
        }
    }

    private async Task ShowFileDetailsAsync(string video)
    {
        var details = $"路径：{video}\n文件格式：{Path.GetExtension(video).TrimStart('.').ToUpperInvariant()}";
        try
        {
            var file = await StorageFile.GetFileFromPathAsync(video);
            var basic = await file.GetBasicPropertiesAsync();
            details += $"\n文件大小：{VideoItem.FormatFileSize(basic.Size)}";
            if (VideoItem.IsImagePath(video))
            {
                var properties = await file.Properties.GetImagePropertiesAsync();
                if (properties.Width > 0 && properties.Height > 0) details += $"\n画面尺寸：{properties.Width} × {properties.Height}";
            }
            else
            {
                var properties = await file.Properties.GetVideoPropertiesAsync();
                if (properties.Width > 0 && properties.Height > 0) details += $"\n画面尺寸：{properties.Width} × {properties.Height}";
                if (properties.Duration > TimeSpan.Zero) details += $"\n时长：{properties.Duration:g}";
            }
        }
        catch (Exception) { /* The file may have unreadable metadata. */ }
        if (closing) return;
        await new ContentDialog
        {
            XamlRoot = Root.XamlRoot,
            Title = Path.GetFileName(video),
            Content = new TextBlock { Text = details, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true },
            CloseButtonText = "关闭"
        }.ShowAsync();
    }

    private async void ErrorAction_Click(object sender, RoutedEventArgs args)
    {
        if (coreDisconnected)
        {
            coreDisconnected = false;
            dismissedErrorMessage = "";
            ErrorBar.IsOpen = false;
            UpdateNotificationHost();
            core.ResetConnection();
            await RefreshAsync();
            SyncPollingTimer();
            return;
        }
        var video = errorVideo;
        var missing = errorVideoMissing;
        ErrorActionButton.IsEnabled = false;
        try
        {
            if (missing) await RelocateWallpaperAsync(video);
            else await ShowFileDetailsAsync(video);
        }
        catch (Exception error) { ShowError(error.Message, video, missing); }
        finally { ErrorActionButton.IsEnabled = true; }
    }

    private async void ImportFiles_Click(object sender, RoutedEventArgs args)
    {
        try
        {
            var files = await CreateWallpaperPicker().PickMultipleFilesAsync();
            if (!closing && files.Count > 0) await ImportAsync(SelectImportPaths(files));
        }
        catch (Exception error) { ShowError(error.Message); }
    }

    private async void AddFolders_Click(object sender, RoutedEventArgs args)
    {
        try
        {
            var folders = ShellHelpers.PickFolders(WinRT.Interop.WindowNative.GetWindowHandle(this));
            if (!closing && folders.Length > 0) await AddFoldersAsync(folders);
        }
        catch (Exception error) { ShowError(error.Message); }
    }

    private async void RescanSources_Click(object sender, RoutedEventArgs args)
    {
        RescanSourcesButton.IsEnabled = false;
        try
        {
            var beforeVideos = state.Videos.ToHashSet(StringComparer.OrdinalIgnoreCase);
            var beforeFolders = state.Folders.Select(folder => folder.Path).ToHashSet(StringComparer.OrdinalIgnoreCase);
            lastAutoRescanAt = DateTimeOffset.UtcNow;
            await SendAsync("rescan");
            if (!closing)
            {
                _ = RefreshRecoveredThumbnailsAsync();
                var added = state.Videos.Count(path => !beforeVideos.Contains(path));
                var removed = beforeVideos.Count(path => !state.Videos.Contains(path, StringComparer.OrdinalIgnoreCase));
                var foldersChanged = state.Folders.Any(folder => !beforeFolders.Contains(folder.Path));
                var title = added > 0 && removed > 0 ? $"已重新扫描，更新 {added} 个壁纸路径" :
                    added > 0 ? $"已重新扫描，新增 {added} 个壁纸" :
                    removed > 0 || foldersChanged ? "已重新扫描，已同步最新壁纸路径" :
                    "已重新扫描壁纸来源";
                var note = state.LibraryTruncated > 0
                    ? $"已达 {CoreClient.MaxVideos} 项上限，另有 {state.LibraryTruncated} 个文件夹壁纸未加载。" : "";
                ShowImportMessage(title, note, state.LibraryTruncated > 0 ? InfoBarSeverity.Warning : InfoBarSeverity.Success,
                    autoClose: state.LibraryTruncated == 0);
            }
        }
        finally { if (!closing) RescanSourcesButton.IsEnabled = true; }
    }

    private void OpenSource_Click(object sender, RoutedEventArgs args)
    {
        if (sender is Button { Tag: string path }) ShellHelpers.RevealInExplorer(path);
    }

    private async void RelocateFolderSource_Click(object sender, RoutedEventArgs args)
    {
        if (sender is not Button { Tag: string oldFolder }) return;
        try
        {
            var picker = new FolderPicker();
            picker.FileTypeFilter.Add("*");
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
            var folder = await picker.PickSingleFolderAsync();
            if (closing || folder is null) return;
            if (string.IsNullOrEmpty(folder.Path))
            {
                ShowError("请选择一个可访问的文件夹。");
                return;
            }
            await SendAsync("relocate-folder", oldFolder, folder.Path);
            if (!closing && state.Error.Length == 0)
            {
                _ = RefreshRecoveredThumbnailsAsync();
                ShowImportMessage("已重新定位壁纸文件夹", folder.Path, InfoBarSeverity.Success, autoClose: true);
            }
        }
        catch (Exception error) { ShowError(error.Message); }
    }

    private async void SourceAction_Click(object sender, RoutedEventArgs args)
    {
        if (sender is not Button { Tag: SourceEntry entry }) return;
        if (entry.IsExcluded)
        {
            await SendAsync("restore-excluded", entry.Path);
            if (!closing && state.Error.Length == 0)
                ShowImportMessage("已恢复被排除的壁纸", Path.GetFileName(entry.Path), InfoBarSeverity.Success, autoClose: true);
        }
        else if (entry.IsFolder) await SendAsync("remove-folder", entry.Path);
        else if (FindItem(entry.Path) is { } item) await RemoveWallpaperAsync(item);
        else await SendAsync("remove", entry.Path);
    }

    private async void RestoreAllExcluded_Click(object sender, RoutedEventArgs args)
    {
        var count = state.Excluded.Length;
        if (count == 0) return;
        await SendAsync("restore-all-excluded");
        if (!closing && state.Error.Length == 0)
            ShowImportMessage($"已恢复全部 {count} 个被排除壁纸", "", InfoBarSeverity.Success, autoClose: true);
    }

    private void Window_DragOver(object sender, DragEventArgs args)
    {
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        args.AcceptedOperation = DataPackageOperation.Copy;
        args.DragUIOverride.Caption = "导入壁纸或文件夹";
        DropOverlay.Visibility = Visibility.Visible;
        args.Handled = true;
    }

    private void Window_DragLeave(object sender, DragEventArgs args)
    {
        DropOverlay.Visibility = Visibility.Collapsed;
    }

    private async void Window_Drop(object sender, DragEventArgs args)
    {
        DropOverlay.Visibility = Visibility.Collapsed;
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        args.Handled = true;
        args.AcceptedOperation = DataPackageOperation.None;
        var deferral = args.GetDeferral();
        ImportSelection selection;
        try
        {
            selection = SelectImportPaths(await args.DataView.GetStorageItemsAsync());
            if (closing) return;
            if (selection.Paths.Length > 0 || selection.FolderPaths.Length > 0)
                args.AcceptedOperation = DataPackageOperation.Copy;
        }
        catch (Exception error)
        {
            ShowError(error.Message);
            return;
        }
        finally { deferral.Complete(); }
        await ImportAsync(selection);
    }

    private sealed record ImportSelection(string[] Paths, string[] FolderPaths, int Unsupported, int Unavailable, int OverLimit);

    private static ImportSelection SelectImportPaths(IEnumerable<IStorageItem> items)
    {
        var paths = new List<string>();
        var folders = new List<string>();
        int unsupported = 0, unavailable = 0, overLimit = 0;
        foreach (var item in items)
        {
            if (item.IsOfType(StorageItemTypes.Folder))
            {
                if (string.IsNullOrEmpty(item.Path) || !Path.IsPathFullyQualified(item.Path) ||
                    item.Path.Length > 32767 || item.Path.Any(char.IsControl)) ++unavailable;
                else if (folders.Count == CoreClient.MaxFolders) ++overLimit;
                else folders.Add(item.Path);
            }
            else if (item is not StorageFile file ||
                (!VideoItem.IsImagePath(file.Name) && !VideoExtensions.Contains(file.FileType, StringComparer.OrdinalIgnoreCase))) ++unsupported;
            else if (string.IsNullOrEmpty(file.Path) || !Path.IsPathFullyQualified(file.Path) || file.Path.Length > 32767 ||
                file.Path.Any(char.IsControl)) ++unavailable;
            else if (paths.Count == CoreClient.MaxVideos) ++overLimit;
            else paths.Add(file.Path);
        }
        return new(paths.ToArray(), folders.ToArray(), unsupported, unavailable, overLimit);
    }

    private async Task AddFoldersAsync(string[] folders)
    {
        try
        {
            var before = state.Videos.ToHashSet(StringComparer.OrdinalIgnoreCase);
            var next = await core.SendAsync("add-folders", folders);
            ApplyState(next);
            if (closing) return;
            var report = next.Import;
            var addedPaths = next.Videos.Where(path => !before.Contains(path)).ToArray();
            var reasons = new List<string>();
            var skipped = 0;
            void AddReason(string label, int count)
            {
                if (count == 0) return;
                skipped += count;
                reasons.Add($"{label} {count} 个");
            }
            AddReason("不可用", report.Unavailable);
            AddReason("路径无效", report.Invalid);
            AddReason("已在来源中", report.Duplicate);
            AddReason("文件夹数量已满", report.Full);
            if (report.Truncated > 0)
                reasons.Add($"已达 {CoreClient.MaxVideos} 项上限，另有 {report.Truncated} 个未加载");
            var hasWarning = skipped > 0 || report.Truncated > 0;
            var title = skipped == 0 ? $"已添加 {report.FoldersAdded} 个文件夹，识别 {report.Added} 个壁纸" :
                $"已添加 {report.FoldersAdded} 个文件夹（识别 {report.Added} 个壁纸），跳过 {skipped} 个";
            var onSettings = PlaybackPage.Visibility == Visibility.Visible;
            ShowImportMessage(title, string.Join("，", reasons),
                !hasWarning ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
                autoClose: !hasWarning && !onSettings,
                actionText: onSettings && addedPaths.Length > 0 ? "查看壁纸" : null,
                action: onSettings && addedPaths.Length > 0 ? () => Navigation.SelectedItem = Navigation.MenuItems[0] : null);
            if (!onSettings && addedPaths.Length > 0) ScrollToWallpaper(addedPaths[0]);
        }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }

    private async Task ImportAsync(ImportSelection selection)
    {
        try
        {
            var before = state.Videos.ToHashSet(StringComparer.OrdinalIgnoreCase);
            int totalAdded = 0, totalFoldersAdded = 0, totalDuplicate = 0, totalUnavailable = 0, totalInvalid = 0, totalFull = 0, totalTruncated = 0;
            if (selection.FolderPaths.Length > 0)
            {
                var next = await core.SendAsync("add-folders", selection.FolderPaths);
                ApplyState(next);
                totalAdded += next.Import.Added;
                totalFoldersAdded += next.Import.FoldersAdded;
                totalDuplicate += next.Import.Duplicate;
                totalUnavailable += next.Import.Unavailable;
                totalInvalid += next.Import.Invalid;
                totalFull += next.Import.Full;
                totalTruncated = Math.Max(totalTruncated, next.Import.Truncated);
            }
            if (selection.Paths.Length > 0)
            {
                var next = await core.SendAsync("import", selection.Paths);
                ApplyState(next);
                totalAdded += next.Import.Added;
                totalDuplicate += next.Import.Duplicate;
                totalUnavailable += next.Import.Unavailable;
                totalInvalid += next.Import.Invalid;
                totalFull += next.Import.Full;
            }
            if (closing) return;
            var addedPaths = state.Videos.Where(path => !before.Contains(path)).ToArray();
            var reasons = new List<string>();
            var skipped = 0;
            void AddReason(string label, int count)
            {
                if (count == 0) return;
                skipped += count;
                reasons.Add($"{label} {count} 个");
            }
            AddReason("格式不支持或路径无效", selection.Unsupported + totalInvalid);
            AddReason("文件或目录不可用", selection.Unavailable + totalUnavailable);
            AddReason("已在壁纸库中", totalDuplicate);
            AddReason("已达上限", totalFull);
            AddReason("超过单批上限", selection.OverLimit);
            if (totalTruncated > 0)
                reasons.Add($"已达 {CoreClient.MaxVideos} 项上限，另有 {totalTruncated} 个未加载");
            var hasWarning = skipped > 0 || totalTruncated > 0;
            string title;
            if (totalFoldersAdded > 0)
                title = skipped == 0 ? $"已添加 {totalFoldersAdded} 个文件夹，导入 {totalAdded} 个壁纸" :
                    $"已添加 {totalFoldersAdded} 个文件夹（导入 {totalAdded} 个），跳过 {skipped} 个";
            else
                title = skipped == 0 ? $"已导入 {totalAdded} 个文件" : $"已导入 {totalAdded} 个，跳过 {skipped} 个";
            var onSettings = PlaybackPage.Visibility == Visibility.Visible;
            ShowImportMessage(title, string.Join("，", reasons),
                !hasWarning ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
                autoClose: !hasWarning && !onSettings,
                actionText: onSettings && addedPaths.Length > 0 ? "查看壁纸" : null,
                action: onSettings && addedPaths.Length > 0 ? () => Navigation.SelectedItem = Navigation.MenuItems[0] : null);
            if (!onSettings && addedPaths.Length > 0) ScrollToWallpaper(addedPaths[0]);
        }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }

    private void ScrollToWallpaper(string path)
    {
        var item = FindItem(path);
        if (item is null) return;
        var grid = item.IsImage ? ImagesGrid : VideosGrid;
        if (grid.Visibility != Visibility.Visible) return;
        grid.SelectedItem = item;
        grid.ScrollIntoView(item, ScrollIntoViewAlignment.Leading);
    }

    private async Task RemoveWallpaperAsync(VideoItem item)
    {
        var savedPath = item.Path;
        var savedFit = item.Fit;
        var savedMuted = item.Muted;
        var savedVolume = item.Volume;
        var savedSpeed = item.Speed;
        var wasActive = string.Equals(state.Active, savedPath, StringComparison.OrdinalIgnoreCase);
        await SendAsync("remove", savedPath);
        if (closing) return;
        var title = wasActive ? $"已移除当前壁纸「{item.Name}」" : $"已从壁纸库移除「{item.Name}」";
        ShowImportMessage(title, "不会删除原文件。", InfoBarSeverity.Informational,
            autoClose: true, seconds: 8, actionText: "撤销",
            action: () => _ = UndoRemoveAsync(savedPath, savedFit, savedMuted, savedVolume, savedSpeed, wasActive));
    }

    private async Task UndoRemoveAsync(string path, int fit, bool muted, int volume, int speed, bool wasActive)
    {
        try
        {
            ApplyState(await core.SendAsync("import", path));
            if (fit != 0) ApplyState(await core.SendAsync("video-fit", path, fit.ToString()));
            if (!VideoItem.IsImagePath(path))
            {
                if (!muted || volume != 100)
                    ApplyState(await core.SendAsync("video-audio", path, muted ? "1" : "0", volume.ToString()));
                if (speed != 100)
                    ApplyState(await core.SendAsync("video-speed", path, speed.ToString()));
            }
            if (wasActive) ApplyState(await core.SendAsync("apply", path));
        }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }

    private VideoItem? FindItem(string path) => library
        .FirstOrDefault(item => string.Equals(item.Path, path, StringComparison.OrdinalIgnoreCase));

    private VideoItem? SelectedWallpaper => (ImagesGrid.SelectedItem ?? VideosGrid.SelectedItem) as VideoItem;

    private void SelectWallpaperItem(VideoItem video)
    {
        if (video.IsImage && images.Contains(video)) { ImagesGrid.SelectedItem = video; VideosGrid.SelectedItem = null; }
        else if (!video.IsImage && videos.Contains(video)) { VideosGrid.SelectedItem = video; ImagesGrid.SelectedItem = null; }
    }

    private void UpdateApplyButton()
    {
        ApplySelectedButton.IsEnabled = SelectedWallpaper is { } item &&
            !string.Equals(item.Path, state.PendingVideo, StringComparison.OrdinalIgnoreCase);
    }

    private void Wallpaper_SelectionChanged(object sender, SelectionChangedEventArgs args)
    {
        if (updating || ImagesGrid is null || VideosGrid is null) return;
        if (args.AddedItems.Count > 0)
        {
            var other = ReferenceEquals(sender, ImagesGrid) ? VideosGrid : ImagesGrid;
            other.SelectedItem = null;
        }
        UpdateApplyButton();
    }

    private async void Wallpaper_DoubleTapped(object sender, DoubleTappedRoutedEventArgs args)
    {
        if (sender is FrameworkElement { DataContext: VideoItem video })
            await SendAsync("apply", video.Path);
    }

    private async void WallpaperGrid_KeyDown(object sender, KeyRoutedEventArgs args)
    {
        if (sender is not GridView { SelectedItem: VideoItem video }) return;
        if (args.Key == VirtualKey.Enter)
        {
            args.Handled = true;
            await SendAsync("apply", video.Path);
        }
        else if (args.Key == VirtualKey.Delete)
        {
            args.Handled = true;
            await RemoveWallpaperAsync(video);
        }
    }

    private void CurrentWallpaper_ContextRequested(UIElement sender, ContextRequestedEventArgs args)
    {
        if (sender is not FrameworkElement element) return;
        var path = DisplayedWallpaperPath;
        var item = FindItem(path);
        if (item is null) return;
        var menu = CreateWallpaperMenu(item);
        if (args.TryGetPosition(element, out var point)) menu.ShowAt(element, new FlyoutShowOptions { Position = point });
        else menu.ShowAt(element);
        args.Handled = true;
    }

    private void CurrentMenu_Click(object sender, RoutedEventArgs args)
    {
        var path = DisplayedWallpaperPath;
        var item = FindItem(path);
        if (item is null || sender is not FrameworkElement element) return;
        CreateWallpaperMenu(item).ShowAt(element);
    }

    private async void ApplySelected_Click(object sender, RoutedEventArgs args)
    {
        if (SelectedWallpaper is { } item) await SendAsync("apply", item.Path);
    }
    private async void ApplyItem_Click(object sender, RoutedEventArgs args) { if (sender is MenuFlyoutItem { Tag: string path }) await SendAsync("apply", path); }
    private async void RefreshThumbnail_Click(object sender, RoutedEventArgs args)
    {
        if (sender is MenuFlyoutItem { Tag: string path } &&
            FindItem(path) is { } item)
            await LoadItemThumbnailAsync(item, force: true);
    }
    private async void Pause_Click(object sender, RoutedEventArgs args) => await SendAsync(state.ManualPaused ? "resume" : "pause");
    private async void Stop_Click(object sender, RoutedEventArgs args) => await SendAsync("stop");
    private string DisplayedWallpaperPath => state.PendingVideo.Length != 0 ? state.PendingVideo : state.Active;
    private void UpdateVolumeReadout(bool muted, int volume)
    {
        CurrentVolumeLabel.Text = $"{volume}%";
        CurrentMuteIcon.Glyph = muted || volume == 0 ? "\uE74F" : "\uE995";
    }
    private async void CurrentMute_Click(object sender, RoutedEventArgs args)
    {
        var path = DisplayedWallpaperPath;
        if (path.Length == 0 || VideoItem.IsImagePath(path)) return;
        volumeCommitTimer.Stop();
        draggingVolume = false;
        lastVolumeInputAt = DateTimeOffset.MinValue;
        if (state.Muted || state.Volume == 0)
        {
            var nextVolume = state.Volume == 0 ? 100 : state.Volume;
            await SendAsync("video-audio", path, "0", nextVolume.ToString());
        }
        else
        {
            await SendAsync("video-mute", path, "1");
        }
    }
    private void CurrentVolumeSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs args)
    {
        if (updating || closing || CurrentVolumeLabel is null) return;
        var path = DisplayedWallpaperPath;
        if (path.Length == 0 || VideoItem.IsImagePath(path)) return;
        var volume = Math.Clamp((int)Math.Round(args.NewValue), 0, 100);
        draggingVolume = true;
        lastVolumeInputAt = DateTimeOffset.UtcNow;
        pendingVolumePath = path;
        pendingVolumeValue = volume;
        UpdateVolumeReadout(volume == 0, volume);
        volumeCommitTimer.Stop();
        volumeCommitTimer.Start();
    }
    private async void CurrentVolumeSlider_PointerCaptureLost(object sender, PointerRoutedEventArgs args)
    {
        volumeCommitTimer.Stop();
        await CommitPendingVolumeAsync(finalCommit: true);
    }
    private async void CurrentVolumeSlider_KeyUp(object sender, KeyRoutedEventArgs args)
    {
        volumeCommitTimer.Stop();
        await CommitPendingVolumeAsync(finalCommit: true);
    }
    private async Task CommitPendingVolumeAsync(bool finalCommit)
    {
        if (!draggingVolume) return;
        var path = pendingVolumePath;
        var volume = pendingVolumeValue;
        var commitAt = lastVolumeInputAt;
        if (finalCommit)
        {
            draggingVolume = false;
            pendingVolumePath = "";
        }
        if (closing || path.Length == 0 || VideoItem.IsImagePath(path)) return;
        var targetMuted = volume > 0 ? false : state.Muted;
        if (volume == state.Volume && targetMuted == state.Muted) return;
        volumeCommitInFlight = true;
        try
        {
            await SendAsync("video-audio", path, targetMuted ? "1" : "0", volume.ToString());
        }
        finally
        {
            volumeCommitInFlight = false;
            if (!finalCommit && lastVolumeInputAt == commitAt)
            {
                draggingVolume = false;
                pendingVolumePath = "";
            }
        }
    }
    private async void Coverage_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && CoverageSelector.SelectedIndex >= 0) await SendAsync("coverage", CoverageSelector.SelectedIndex.ToString()); }
    private async void MuteOtherAudio_Toggled(object sender, RoutedEventArgs args) { if (!updating) await SendAsync("mute-other-audio", MuteOtherAudioToggle.IsOn ? "1" : "0"); }
    private async void Startup_Toggled(object sender, RoutedEventArgs args) { if (!updating) await SendAsync("startup", StartupToggle.IsOn ? "1" : "0"); }
    private async void StartupUpdate_Click(object sender, RoutedEventArgs args)
    {
        StartupUpdateButton.IsEnabled = false;
        try { await SendAsync("startup", "1"); }
        finally { if (!closing) StartupUpdateButton.IsEnabled = true; }
    }
    private void Navigation_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (LibraryPage is null) return;
        var page = (args.SelectedItem as NavigationViewItem)?.Tag?.ToString() ?? "library";
        LibraryPage.Visibility = page == "library" ? Visibility.Visible : Visibility.Collapsed;
        PlaybackPage.Visibility = page == "playback" ? Visibility.Visible : Visibility.Collapsed;
        PageHeading.Visibility = page == "playback" ? Visibility.Visible : Visibility.Collapsed;
        WallpaperSearch.Visibility = LibraryPage.Visibility;
        LibraryActions.Visibility = page == "library" ? Visibility.Visible : Visibility.Collapsed;
        if (ImportBar.IsOpen && ImportBar.Severity is InfoBarSeverity.Success or InfoBarSeverity.Informational && importAction is null)
        {
            importDismissTimer.Stop();
            ImportBar.IsOpen = false;
            UpdateNotificationHost();
        }
        if (page == "library") _ = LoadThumbnailsAsync();
    }
}
