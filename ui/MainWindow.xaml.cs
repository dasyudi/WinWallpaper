using System.Collections.ObjectModel;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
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
    public string Glyph => IsFolder ? "\uE8B7" : "\uE714";
    public string KindLabel => IsExcluded ? "已排除视频" : IsFolder ? "文件夹" : "单个视频";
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
    private readonly ObservableCollection<VideoItem> videos = [];
    private readonly ObservableCollection<SourceEntry> videoSources = [];
    private readonly ObservableCollection<SourceEntry> emptyFolderSources = [];
    private readonly ObservableCollection<SourceEntry> excludedSources = [];
    private static readonly TimeSpan IdlePollInterval = TimeSpan.FromSeconds(1);
    private static readonly TimeSpan PendingPollInterval = TimeSpan.FromMilliseconds(100);
    private readonly DispatcherTimer timer = new() { Interval = IdlePollInterval };
    private readonly DispatcherTimer volumeCommitTimer = new() { Interval = TimeSpan.FromMilliseconds(150) };
    private readonly DispatcherTimer dragLeaveTimer = new() { Interval = TimeSpan.FromMilliseconds(60) };
    private readonly DispatcherTimer importDismissTimer = new();
    private readonly bool isTest;
    private CoreState state = new();
    private CoreState? lastSourcesState;
    private Dictionary<string, bool>? standaloneAvailabilityCache;
    private bool updating, refreshing, closing, pausedByMinimize, coreDisconnected;
    private bool volumeDragActive, volumePointerDown, volumeCommitRunning, volumeCommitPending, volumeFinalCommitRequested;
    private bool dialogOpen, compactCurrentCard, xamlRootSubscribed, themeApplied, internalReorderDragging;
    private const string ReorderDragKey = "WinWallpaper.ReorderPath";
    private VideoItem? draggingItem, dropTargetItem;
    private int dragTargetIndex = -1;
    private DateTimeOffset lastMinSizeCheckAt = DateTimeOffset.MinValue;
    private ScrollViewer? videosScrollViewer;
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
    private static readonly int[] SlideshowIntervalPresets = [0, 1, 5, 15, 30, 60, 180, 1440];
    private const int DefaultWindowWidth = 1160, DefaultWindowHeight = 800, MaxCachedThumbnails = 96;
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
        CurrentVolumeSlider.AddHandler(UIElement.PointerPressedEvent, new PointerEventHandler(CurrentVolumeSlider_PointerPressed), handledEventsToo: true);
        CurrentVolumeSlider.AddHandler(UIElement.PointerReleasedEvent, new PointerEventHandler(CurrentVolumeSlider_PointerReleased), handledEventsToo: true);
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(TitleBar);
        if (AppWindowTitleBar.IsCustomizationSupported())
            AppWindow.TitleBar.PreferredHeightOption = TitleBarHeightOption.Standard;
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
            presenter.IsMaximizable = true;
        UpdateWindowMinSize();
        AppWindow.Changed += Window_Changed;
        Activated += Window_Activated;
        core = new CoreClient(test?.DataDirectory);
        VideosGrid.ItemsSource = videos;
        VideoSourcesList.ItemsSource = videoSources;
        EmptyFoldersList.ItemsSource = emptyFolderSources;
        ExcludedWallpapersList.ItemsSource = excludedSources;
        timer.Tick += async (_, _) => await RefreshAsync();
        volumeCommitTimer.Tick += (_, _) =>
        {
            volumeCommitTimer.Stop();
            RequestVolumeCommit(finalCommit: !volumePointerDown);
        };
        dragLeaveTimer.Tick += (_, _) =>
        {
            dragLeaveTimer.Stop();
            if (!closing) DropOverlay.Visibility = Visibility.Collapsed;
        };
        importDismissTimer.Tick += (_, _) =>
        {
            importDismissTimer.Stop();
            if (!closing) { ImportBar.IsOpen = false; UpdateNotificationHost(); }
        };
        if (test?.PackageOnly != true) Root.Loaded += async (_, _) =>
        {
            if (!xamlRootSubscribed && Root.XamlRoot is not null)
            {
                xamlRootSubscribed = true;
                Root.XamlRoot.Changed += (_, _) => UpdateWindowMinSize(force: true);
            }
            UpdateWindowMinSize(force: true);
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
            ClearDragState();
            pausedByMinimize = false;
            timer.Stop();
            volumeCommitTimer.Stop();
            dragLeaveTimer.Stop();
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

    private void UpdateWindowMinSize(bool force = false)
    {
        if (closing || IsWindowMinimized() || AppWindow.Presenter is not OverlappedPresenter presenter) return;
        var now = DateTimeOffset.UtcNow;
        if (!force && now - lastMinSizeCheckAt < TimeSpan.FromMilliseconds(200)) return;
        lastMinSizeCheckAt = now;
        var scale = Root.XamlRoot?.RasterizationScale is > 0 and var xamlScale
            ? xamlScale
            : ShellHelpers.GetWindowScale(WinRT.Interop.WindowNative.GetWindowHandle(this));
        var area = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        var minWidth = Math.Min((int)Math.Round(MinWindowWidth * scale), area.Width);
        var minHeight = Math.Min((int)Math.Round(MinWindowHeight * scale), area.Height);
        if (presenter.PreferredMinimumWidth != minWidth) presenter.PreferredMinimumWidth = minWidth;
        if (presenter.PreferredMinimumHeight != minHeight) presenter.PreferredMinimumHeight = minHeight;
    }

    private void Window_Changed(AppWindow sender, AppWindowChangedEventArgs args)
    {
        if (closing) return;
        if (args.DidPositionChange || args.DidSizeChange)
            UpdateWindowMinSize(force: false);
        if (isTest || (!args.DidPresenterChange && !args.DidSizeChange && !args.DidVisibilityChange)) return;
        var wasPaused = pausedByMinimize;
        SyncPollingTimer();
        if (wasPaused && !pausedByMinimize && !coreDisconnected) _ = RefreshAsync();
    }

    private void Window_Activated(object sender, WindowActivatedEventArgs args)
    {
        if (closing) return;
        if (args.WindowActivationState == WindowActivationState.Deactivated)
        {
            ClearDragState();
            dragLeaveTimer.Stop();
            if (DropOverlay.Visibility == Visibility.Visible) DropOverlay.Visibility = Visibility.Collapsed;
            if (volumePointerDown)
            {
                volumePointerDown = false;
                volumeCommitTimer.Stop();
                RequestVolumeCommit(finalCommit: true);
            }
            return;
        }
        if (isTest) return;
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
        if (closing || AppWindow?.TitleBar is not { } titleBar) return;
        var dark = Root.RequestedTheme == ElementTheme.Dark ||
            (Root.RequestedTheme == ElementTheme.Default && Root.ActualTheme == ElementTheme.Dark);
        var foreground = dark ? Microsoft.UI.Colors.White : Microsoft.UI.Colors.Black;
        titleBar.ButtonBackgroundColor = Microsoft.UI.Colors.Transparent;
        titleBar.ButtonInactiveBackgroundColor = Microsoft.UI.Colors.Transparent;
        titleBar.ButtonForegroundColor = foreground;
        titleBar.ButtonInactiveForegroundColor = dark ? Microsoft.UI.Colors.DarkGray : Microsoft.UI.Colors.Gray;
        titleBar.ButtonHoverForegroundColor = foreground;
        titleBar.ButtonHoverBackgroundColor = dark ? Windows.UI.Color.FromArgb(32, 255, 255, 255) : Windows.UI.Color.FromArgb(24, 0, 0, 0);
        titleBar.ButtonPressedForegroundColor = foreground;
        titleBar.ButtonPressedBackgroundColor = dark ? Windows.UI.Color.FromArgb(48, 255, 255, 255) : Windows.UI.Color.FromArgb(36, 0, 0, 0);
    }

    private async Task RefreshAsync()
    {
        if (refreshing || closing || internalReorderDragging) return;
        refreshing = true;
        try
        {
            var next = await core.ReadAsync();
            if (closing || internalReorderDragging) return;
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
            ToolTipService.SetToolTip(CurrentTitle, displayedWallpaper.Length == 0 ? null : Path.GetFileName(displayedWallpaper));
            PlaybackStatus.Text = hasPendingWallpaper && next.ResourcesReleased ? $"等待应用 · {next.Status}" : next.Status;
            ToolTipService.SetToolTip(PlaybackStatus, PlaybackStatus.Text);
            bool hasWallpaper = displayedWallpaper.Length > 0;
            PauseButton.Visibility = Visibility.Visible;
            PauseButton.IsEnabled = next.Running;
            StopButton.IsEnabled = next.Running;
            NextWallpaperButton.IsEnabled = CanSwitchNextWallpaper(next, displayedWallpaper);
            CurrentMenuButton.IsEnabled = hasWallpaper;
            CurrentVolumePanel.Visibility = hasWallpaper ? Visibility.Visible : Visibility.Collapsed;
            CurrentMuteButton.IsEnabled = next.Running && hasWallpaper;
            CurrentVolumeSlider.IsEnabled = next.Running && hasWallpaper;
            if (volumeDragActive && !string.Equals(pendingVolumePath, displayedWallpaper, StringComparison.OrdinalIgnoreCase))
            {
                volumeCommitTimer.Stop();
                volumeDragActive = false;
                volumePointerDown = false;
                volumeCommitPending = false;
                volumeFinalCommitRequested = false;
                pendingVolumePath = "";
            }
            if (!volumeDragActive && !volumeCommitRunning &&
                DateTimeOffset.UtcNow - lastVolumeInputAt >= VolumeSyncGrace)
            {
                var volume = Math.Clamp(next.Volume, 0, 100);
                CurrentVolumeSlider.Value = volume;
                UpdateVolumeReadout(next.Muted || next.MutedByOtherAudio, volume,
                    mutedByOtherAudio: next.MutedByOtherAudio && !next.Muted && volume > 0);
            }
            CurrentPlaceholder.Glyph = "\uE714";
            PauseLabel.Text = next.ManualPaused ? "恢复" : "暂停";
            PauseIcon.Glyph = next.ManualPaused ? "\uE768" : "\uE769";
            CoverageSelector.SelectedIndex = !next.PauseFullscreen ? 0 : next.ReleaseOnCover ? 2 : 1;
            BatteryPolicySelector.SelectedIndex = Math.Clamp(next.BatteryPolicy, 0, 2);
            SlideshowIntervalSelector.SelectedIndex = ResolveSlideshowIntervalIndex(next.SlideshowInterval);
            SlideshowModeSelector.SelectedIndex = Math.Clamp(next.SlideshowMode, 0, 1);
            SlideshowOptionsPanel.Visibility = next.SlideshowInterval > 0 ? Visibility.Visible : Visibility.Collapsed;
            MuteOtherAudioToggle.IsOn = next.MuteOnOtherAudio;
            ThemeSelector.SelectedIndex = Math.Clamp(next.Theme, 0, 2);
            if (!themeApplied || next.Theme != previous.Theme)
            {
                themeApplied = true;
                ApplyTheme(next.Theme);
            }
            StartupToggle.IsOn = next.Startup;
            var startupUpdateVisibility = next.StartupNeedsUpdate ? Visibility.Visible : Visibility.Collapsed;
            StartupUpdateButton.Visibility = startupUpdateVisibility;
            StartupUpdatePanel.Visibility = startupUpdateVisibility;
            if (next.LibraryTruncated > 0)
            {
                LibraryTruncatedBanner.Text = $"已达 {CoreClient.MaxVideos} 项上限，另有 {next.LibraryTruncated} 个文件夹壁纸未加载";
                ToolTipService.SetToolTip(LibraryTruncatedBanner, LibraryTruncatedBanner.Text);
                LibraryTruncatedBanner.Visibility = Visibility.Visible;
            }
            else
            {
                LibraryTruncatedBanner.Visibility = Visibility.Collapsed;
                ToolTipService.SetToolTip(LibraryTruncatedBanner, null);
            }
            if (next.Error != previous.Error || next.ErrorVideo != previous.ErrorVideo || next.ErrorVideoMissing != previous.ErrorVideoMissing)
            {
                dismissedErrorMessage = "";
                if (next.Error.Length > 0) ShowCoreError(next);
                else if (showingCoreError) { ErrorBar.IsOpen = false; UpdateNotificationHost(); }
            }
            var (libraryChanged, preferencesChanged) = UpdateLibraryItems(next, previous);
            if (libraryChanged || (preferencesChanged && (FilterSelector.SelectedIndex is 1 or 2 or 3 || SortSelector.SelectedIndex != 0)))
                UpdateLibraryView();
            else UpdateApplyButton();
            if (SourcesChanged(lastSourcesState, next))
            {
                lastSourcesState = next;
                UpdateSourcesView(next);
            }
            UpdateRepairPathsButton();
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

    private (bool LibraryChanged, bool PreferencesChanged) UpdateLibraryItems(CoreState next, CoreState previous)
    {
        var changed = library.Count != next.Videos.Length;
        if (!changed)
        {
            for (var i = 0; i < library.Count; ++i)
            {
                if (!string.Equals(library[i].Path, next.Videos[i], StringComparison.OrdinalIgnoreCase))
                {
                    changed = true;
                    break;
                }
            }
        }
        var prefsChanged = false;
        if (changed)
        {
            var existing = new Dictionary<string, VideoItem>(library.Count, StringComparer.OrdinalIgnoreCase);
            foreach (var item in library) existing[item.Path] = item;
            library.Clear();
            foreach (var path in next.Videos)
                library.Add(existing.GetValueOrDefault(path) ?? new VideoItem(path));
            var activeItems = library.ToHashSet();
            cachedThumbnails.RemoveAll(item => !activeItems.Contains(item));
        }
        if (next.StandaloneFiles.Length == 0 || next.StandaloneFileStates.Length != next.StandaloneFiles.Length)
        {
            standaloneAvailabilityCache = null;
        }
        else if (standaloneAvailabilityCache is null ||
            !SameStringArray(previous.StandaloneFiles, next.StandaloneFiles) ||
            !previous.StandaloneFileStates.SequenceEqual(next.StandaloneFileStates))
        {
            standaloneAvailabilityCache = new Dictionary<string, bool>(next.StandaloneFiles.Length, StringComparer.OrdinalIgnoreCase);
            for (var i = 0; i < next.StandaloneFiles.Length; ++i)
                standaloneAvailabilityCache[next.StandaloneFiles[i]] = next.StandaloneFileStates[i];
        }
        var settings = next.VideoSettings;
        for (var index = 0; index < library.Count; ++index)
        {
            var item = library[index];
            var prevMuted = item.Muted;
            var prevVolume = item.Volume;
            var prevPinned = item.Pinned;
            var prevFavorite = item.Favorite;
            var prevMissing = item.IsMissing;
            item.SetPreferences(index < settings.Length ? settings[index] : new WallpaperPreferences());
            if (standaloneAvailabilityCache is not null && standaloneAvailabilityCache.TryGetValue(item.Path, out var available))
                item.ApplyKnownAvailability(available);
            if (prevMuted != item.Muted || prevVolume != item.Volume ||
                prevPinned != item.Pinned || prevFavorite != item.Favorite || prevMissing != item.IsMissing)
                prefsChanged = true;
            item.SetActive(string.Equals(item.Path, next.Active, StringComparison.OrdinalIgnoreCase));
            var isPending = next.PendingVideo.Length > 0 &&
                string.Equals(item.Path, next.PendingVideo, StringComparison.OrdinalIgnoreCase);
            item.SetPending(isPending, next.ResourcesReleased);
        }
        return (changed, prefsChanged);
    }

    private static bool SameStringArray(string[] left, string[] right)
    {
        if (ReferenceEquals(left, right)) return true;
        if (left.Length != right.Length) return false;
        for (var i = 0; i < left.Length; ++i)
            if (!string.Equals(left[i], right[i], StringComparison.OrdinalIgnoreCase)) return false;
        return true;
    }

    private static bool SourcesChanged(CoreState? previous, CoreState next)
    {
        if (previous is null) return true;
        return !previous.Folders.SequenceEqual(next.Folders) ||
            !SameStringArray(previous.StandaloneFiles, next.StandaloneFiles) ||
            !previous.StandaloneFileStates.SequenceEqual(next.StandaloneFileStates) ||
            !SameStringArray(previous.Excluded, next.Excluded);
    }

    private void UpdateSourcesView(CoreState next)
    {
        var nextVideoSources = new List<SourceEntry>();
        var nextEmptyFolders = new List<SourceEntry>();
        var nextExcluded = new List<SourceEntry>();
        foreach (var folder in next.Folders)
        {
            if (!folder.Available || folder.VideoCount == 0)
            {
                nextEmptyFolders.Add(new SourceEntry
                {
                    Path = folder.Path,
                    IsFolder = true,
                    IsAvailable = folder.Available,
                    Detail = folder.Available ? "未发现视频" : "目录不可用"
                });
                continue;
            }
            nextVideoSources.Add(new SourceEntry
            {
                Path = folder.Path,
                IsFolder = true,
                IsAvailable = folder.Available,
                Detail = $"{folder.VideoCount} 个视频"
            });
        }
        for (var i = 0; i < next.StandaloneFiles.Length; ++i)
        {
            var file = next.StandaloneFiles[i];
            var available = i < next.StandaloneFileStates.Length ? next.StandaloneFileStates[i] : true;
            nextVideoSources.Add(new SourceEntry
            {
                Path = file,
                IsFolder = false,
                IsAvailable = available,
                Detail = available ? Path.GetExtension(file).TrimStart('.').ToUpperInvariant() : "找不到原文件"
            });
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
        SyncValueCollection(videoSources, nextVideoSources);
        SyncValueCollection(emptyFolderSources, nextEmptyFolders);
        SyncValueCollection(excludedSources, nextExcluded);
        VideoSourceCount.Text = $"{videoSources.Count} 项";
        VideoSourcesEmptyState.Visibility = videoSources.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        EmptyFoldersCard.Visibility = emptyFolderSources.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        EmptyFolderCount.Text = $"{emptyFolderSources.Count} 项";
        ExcludedWallpapersCard.Visibility = excludedSources.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        ExcludedCount.Text = $"{excludedSources.Count} 项";
    }

    internal static void SyncValueCollection<T>(ObservableCollection<T> target, IReadOnlyList<T> source)
    {
        if (target.Count == source.Count && target.SequenceEqual(source)) return;
        if (source.Count == 0)
        {
            if (target.Count > 0) target.Clear();
            return;
        }
        if (target.Count == 0)
        {
            for (var i = 0; i < source.Count; ++i) target.Add(source[i]);
            return;
        }
        var comparer = EqualityComparer<T>.Default;
        var retained = new HashSet<T>(source, comparer);
        for (var i = target.Count - 1; i >= 0; --i)
        {
            if (!retained.Contains(target[i])) target.RemoveAt(i);
        }
        for (var i = 0; i < source.Count; ++i)
        {
            var expected = source[i];
            if (i < target.Count && comparer.Equals(target[i], expected)) continue;
            var existingIndex = -1;
            for (var j = i + 1; j < target.Count; ++j)
            {
                if (comparer.Equals(target[j], expected)) { existingIndex = j; break; }
            }
            if (existingIndex > i) target.Move(existingIndex, i);
            else target.Insert(i, expected);
        }
        while (target.Count > source.Count) target.RemoveAt(target.Count - 1);
    }

    private void UpdateLibraryView()
    {
        var query = WallpaperSearch.Text.Trim();
        var filterIndex = FilterSelector?.SelectedIndex ?? 0;
        var sortIndex = SortSelector?.SelectedIndex ?? 0;
        var filtering = query.Length > 0 || filterIndex != 0;

        var matchingVideos = new List<VideoItem>(library.Count);
        foreach (var item in library)
        {
            if (!item.FileName.Contains(query, StringComparison.OrdinalIgnoreCase)) continue;
            if (filterIndex == 1 && !item.Favorite) continue;
            if (filterIndex == 2 && (item.Muted || item.Volume <= 0)) continue;
            if (filterIndex == 3 && !item.IsMissing) continue;
            matchingVideos.Add(item);
        }
        ApplySort(matchingVideos, sortIndex);

        var canReorder = CanManualReorder(query, filterIndex, sortIndex, matchingVideos.Count);
        VideosGrid.CanDragItems = canReorder;
        VideosGrid.CanReorderItems = false;
        VideosGrid.AllowDrop = canReorder;

        UpdateLibrarySection(VideosGrid, videos, matchingVideos, EmptyState,
            !filtering ? "尚未导入视频" :
            filterIndex == 1 ? "还没有收藏的壁纸" :
            filterIndex == 2 ? "没有开启声音的视频" :
            filterIndex == 3 ? "没有缺失的视频" : "没有匹配的视频");
        VideoCount.Text = !filtering ? $"{videos.Count} 个视频" : $"{videos.Count} / {library.Count} 个视频";
        UpdateWallpaperGridLayout(VideosGrid);
        UpdateApplyButton();
        if (sortIndex is 2 or 3 || filterIndex == 3)
            _ = EnsureLibraryMetadataAsync();
    }

    internal static bool CanManualReorder(string searchQuery, int filterIndex, int sortIndex, int visibleCount) =>
        string.IsNullOrWhiteSpace(searchQuery) && filterIndex == 0 && sortIndex == 0 && visibleCount > 1;

    internal static string[] NormalizeReorderedPaths(IReadOnlyList<VideoItem> items)
    {
        var ordered = new string[items.Count];
        var index = 0;
        for (var i = 0; i < items.Count; ++i)
            if (items[i].Pinned) ordered[index++] = items[i].Path;
        for (var i = 0; i < items.Count; ++i)
            if (!items[i].Pinned) ordered[index++] = items[i].Path;
        return ordered;
    }

    private static void ApplySort(List<VideoItem> items, int sortIndex)
    {
        if (items.Count <= 1) return;
        if (sortIndex == 0)
        {
            var pinnedCount = 0;
            var needsPinSort = false;
            for (var i = 0; i < items.Count; ++i)
            {
                if (items[i].Pinned)
                {
                    if (i != pinnedCount) { needsPinSort = true; break; }
                    ++pinnedCount;
                }
            }
            if (needsPinSort)
            {
                var stable = items.Where(item => item.Pinned).Concat(items.Where(item => !item.Pinned)).ToList();
                items.Clear();
                items.AddRange(stable);
            }
            return;
        }
        switch (sortIndex)
        {
            case 1:
                items.Sort((a, b) =>
                {
                    var pinCmp = b.Pinned.CompareTo(a.Pinned);
                    return pinCmp != 0 ? pinCmp : StringComparer.CurrentCultureIgnoreCase.Compare(a.FileName, b.FileName);
                });
                break;
            case 2:
                items.Sort((a, b) =>
                {
                    var pinCmp = b.Pinned.CompareTo(a.Pinned);
                    if (pinCmp != 0) return pinCmp;
                    var cmp = Nullable.Compare(b.FileSizeBytes, a.FileSizeBytes);
                    return cmp != 0 ? cmp : StringComparer.CurrentCultureIgnoreCase.Compare(a.FileName, b.FileName);
                });
                break;
            case 3:
                items.Sort((a, b) =>
                {
                    var pinCmp = b.Pinned.CompareTo(a.Pinned);
                    if (pinCmp != 0) return pinCmp;
                    var cmp = Nullable.Compare(b.LastWriteTimeUtc, a.LastWriteTimeUtc);
                    return cmp != 0 ? cmp : StringComparer.CurrentCultureIgnoreCase.Compare(a.FileName, b.FileName);
                });
                break;
        }
    }

    internal static int CalculateReorderTargetIndex(
        double x, double y, double slotWidth, double slotHeight,
        int columns, int itemCount, int pinnedCount, bool draggingPinned)
    {
        if (itemCount <= 1 || slotWidth <= 0 || slotHeight <= 0) return 0;
        var safeColumns = Math.Max(1, columns);
        var col = Math.Clamp((int)Math.Floor(x / slotWidth), 0, safeColumns - 1);
        var row = Math.Max(0, (int)Math.Floor(y / slotHeight));
        var clamped = Math.Clamp(row * safeColumns + col, 0, itemCount - 1);
        var clampedPinned = Math.Clamp(pinnedCount, 0, itemCount);
        var minIndex = draggingPinned ? 0 : Math.Min(clampedPinned, itemCount - 1);
        var maxIndex = draggingPinned ? Math.Max(0, clampedPinned - 1) : itemCount - 1;
        return minIndex <= maxIndex ? Math.Clamp(clamped, minIndex, maxIndex) : clamped;
    }

    internal static int ResolveDropIndicatorSide(int sourceIndex, int targetIndex) =>
        targetIndex < sourceIndex ? -1 : targetIndex > sourceIndex ? 1 : 0;

    private void ClearDragState()
    {
        draggingItem?.SetDragging(false);
        draggingItem = null;
        dropTargetItem?.SetDropIndicator(0);
        dropTargetItem = null;
        dragTargetIndex = -1;
        internalReorderDragging = false;
    }

    private bool IsInternalReorderDrag(DragEventArgs args) =>
        internalReorderDragging && draggingItem is not null &&
        !args.DataView.Contains(StandardDataFormats.StorageItems);

    private double MeasureGridRowHeight(ItemsWrapGrid panel, int columns)
    {
        if (videos.Count > columns &&
            VideosGrid.ContainerFromIndex(0) is FrameworkElement first &&
            VideosGrid.ContainerFromIndex(columns) is FrameworkElement nextRow)
        {
            var y0 = first.TransformToVisual(panel).TransformPoint(default).Y;
            var y1 = nextRow.TransformToVisual(panel).TransformPoint(default).Y;
            if (y1 - y0 > 40.0) return y1 - y0;
        }
        var start = Math.Max(0, panel.FirstVisibleIndex);
        var end = Math.Min(videos.Count - 1, Math.Max(start, panel.LastVisibleIndex));
        for (var i = start; i <= end; ++i)
        {
            if (VideosGrid.ContainerFromIndex(i) is FrameworkElement { ActualHeight: > 40.0 } container)
                return container.ActualHeight + container.Margin.Top + container.Margin.Bottom;
        }
        return 194.0;
    }

    private int ResolveDragTargetIndex(DragEventArgs args)
    {
        if (draggingItem is null || videos.Count <= 1) return -1;
        if (VideosGrid.ItemsPanelRoot is not ItemsWrapGrid panel) return videos.IndexOf(draggingItem);
        var slotWidth = !double.IsNaN(panel.ItemWidth) && panel.ItemWidth > 0 ? panel.ItemWidth : 239.0;
        var columns = panel.MaximumRowsOrColumns > 0
            ? panel.MaximumRowsOrColumns
            : Math.Max(1, (int)Math.Floor((VideosGrid.ActualWidth + 12.0) / slotWidth));
        var slotHeight = MeasureGridRowHeight(panel, columns);
        var pos = args.GetPosition(panel);
        var pinnedCount = 0;
        for (var i = 0; i < videos.Count; ++i)
            if (videos[i].Pinned) ++pinnedCount;
        return CalculateReorderTargetIndex(pos.X, pos.Y, slotWidth, slotHeight, columns, videos.Count, pinnedCount, draggingItem.Pinned);
    }

    private void HandleReorderDragOver(DragEventArgs args)
    {
        if (!IsInternalReorderDrag(args)) return;
        args.AcceptedOperation = DataPackageOperation.Move;
        args.DragUIOverride.IsCaptionVisible = false;
        args.DragUIOverride.IsGlyphVisible = false;
        args.Handled = true;
        if (videosScrollViewer is { ScrollableHeight: > 0 } scroller)
        {
            var viewportPos = args.GetPosition(VideosGrid);
            const double edgeZone = 48.0;
            if (viewportPos.Y is >= -24.0 and < edgeZone && scroller.VerticalOffset > 0)
            {
                var delta = Math.Clamp((edgeZone - viewportPos.Y) * 0.35, 6.0, 24.0);
                scroller.ChangeView(null, Math.Max(0, scroller.VerticalOffset - delta), null, disableAnimation: true);
            }
            else if (viewportPos.Y > VideosGrid.ActualHeight - edgeZone && viewportPos.Y <= VideosGrid.ActualHeight + 24.0 &&
                scroller.VerticalOffset < scroller.ScrollableHeight)
            {
                var delta = Math.Clamp((viewportPos.Y - (VideosGrid.ActualHeight - edgeZone)) * 0.35, 6.0, 24.0);
                scroller.ChangeView(null, Math.Min(scroller.ScrollableHeight, scroller.VerticalOffset + delta), null, disableAnimation: true);
            }
        }
        var targetIndex = ResolveDragTargetIndex(args);
        var sourceIndex = videos.IndexOf(draggingItem!);
        dragTargetIndex = targetIndex;
        var side = sourceIndex >= 0 && targetIndex >= 0 ? ResolveDropIndicatorSide(sourceIndex, targetIndex) : 0;
        var nextTarget = side != 0 && targetIndex >= 0 && targetIndex < videos.Count ? videos[targetIndex] : null;
        if (!ReferenceEquals(dropTargetItem, nextTarget))
        {
            dropTargetItem?.SetDropIndicator(0);
            dropTargetItem = nextTarget;
        }
        dropTargetItem?.SetDropIndicator(side);
    }

    private async Task HandleReorderDropAsync(DragEventArgs args)
    {
        if (!IsInternalReorderDrag(args)) return;
        var item = draggingItem!;
        var targetIndex = ResolveDragTargetIndex(args);
        if (targetIndex < 0) targetIndex = dragTargetIndex;
        var sourceIndex = videos.IndexOf(item);
        args.AcceptedOperation = DataPackageOperation.Move;
        args.Handled = true;
        ClearDragState();
        if (sourceIndex >= 0 && targetIndex >= 0 && sourceIndex != targetIndex && targetIndex < videos.Count)
        {
            videos.Move(sourceIndex, targetIndex);
            VideosGrid.SelectedItem = item;
            var reordered = NormalizeReorderedPaths(videos);
            if (!SameStringArray(reordered, state.Videos))
                await SendAsync("reorder", reordered);
            else
                UpdateLibraryView();
        }
    }

    private void VideosGrid_DragItemsStarting(object sender, DragItemsStartingEventArgs args)
    {
        if (closing || !VideosGrid.CanDragItems || args.Items.FirstOrDefault() is not VideoItem item)
        {
            args.Cancel = true;
            return;
        }
        ClearDragState();
        draggingItem = item;
        internalReorderDragging = true;
        item.SetDragging(true);
        args.Data.RequestedOperation = DataPackageOperation.Move;
        args.Data.Properties[ReorderDragKey] = item.Path;
        args.Data.SetText(item.FileName);
        dragLeaveTimer.Stop();
        if (DropOverlay.Visibility == Visibility.Visible) DropOverlay.Visibility = Visibility.Collapsed;
    }

    private void VideosGrid_DragOver(object sender, DragEventArgs args) => HandleReorderDragOver(args);

    private async void VideosGrid_Drop(object sender, DragEventArgs args)
    {
        if (IsInternalReorderDrag(args)) await HandleReorderDropAsync(args);
    }

    private void VideosGrid_DragItemsCompleted(ListViewBase sender, DragItemsCompletedEventArgs args) => ClearDragState();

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
            if ((SortSelector?.SelectedIndex ?? 0) is 2 or 3 || (FilterSelector?.SelectedIndex ?? 0) == 3)
                UpdateLibraryView();
            UpdateRepairPathsButton();
        }
        catch (OperationCanceledException) { }
        finally { metadataScanRunning = false; }
    }

    private void FilterSort_SelectionChanged(object sender, SelectionChangedEventArgs args)
    {
        if (closing || VideosGrid is null) return;
        var wasUpdating = updating;
        updating = true;
        try { UpdateLibraryView(); }
        finally { updating = wasUpdating; }
        _ = LoadThumbnailsAsync();
    }

    internal static bool ShouldUseCompactCurrentCard(double width, bool currentlyCompact)
    {
        if (double.IsNaN(width) || width <= 0) return currentlyCompact;
        return currentlyCompact ? width < 700.0 : width < 660.0;
    }

    internal static (int Columns, double ItemWidth) CalculateWallpaperGridMetrics(double availableWidth)
    {
        if (double.IsNaN(availableWidth) || availableWidth <= 0)
            return (3, 254.0);
        const double gap = 12.0;
        const double minSlotWidth = 220.0;
        var usable = availableWidth + gap;
        var columns = Math.Max(1, (int)Math.Floor(usable / minSlotWidth));
        var slotWidth = Math.Floor((usable - 1.0) / columns);
        return (columns, Math.Max(180.0 + gap, slotWidth));
    }

    private void CurrentWallpaperCard_SizeChanged(object sender, SizeChangedEventArgs args)
    {
        if (closing) return;
        var wantCompact = ShouldUseCompactCurrentCard(args.NewSize.Width, compactCurrentCard);
        if (wantCompact == compactCurrentCard) return;
        compactCurrentCard = wantCompact;
        if (compactCurrentCard)
        {
            CurrentCardGrid.ColumnSpacing = 16;
            CurrentCardGrid.RowSpacing = 12;
            CurrentThumbColumn.Width = new GridLength(128);
            CurrentThumbFrame.Height = 72;
            Grid.SetColumn(CurrentInfoPanel, 1);
            Grid.SetColumnSpan(CurrentInfoPanel, 2);
            Grid.SetRow(CurrentControlsPanel, 1);
            Grid.SetColumn(CurrentControlsPanel, 0);
            Grid.SetColumnSpan(CurrentControlsPanel, 3);
            CurrentControlsPanel.HorizontalAlignment = HorizontalAlignment.Stretch;
            CurrentButtonsColumn.Width = new GridLength(1, GridUnitType.Star);
            CurrentVolumeColumn.Width = GridLength.Auto;
            Grid.SetRow(CurrentActionButtons, 0);
            Grid.SetColumn(CurrentActionButtons, 0);
            CurrentActionButtons.HorizontalAlignment = HorizontalAlignment.Left;
            Grid.SetRow(CurrentVolumePanel, 0);
            Grid.SetColumn(CurrentVolumePanel, 1);
            CurrentVolumePanel.Margin = new Thickness(12, 0, 0, 0);
            CurrentVolumePanel.HorizontalAlignment = HorizontalAlignment.Right;
        }
        else
        {
            CurrentCardGrid.ColumnSpacing = 20;
            CurrentCardGrid.RowSpacing = 0;
            CurrentThumbColumn.Width = new GridLength(160);
            CurrentThumbFrame.Height = 90;
            Grid.SetColumn(CurrentInfoPanel, 1);
            Grid.SetColumnSpan(CurrentInfoPanel, 1);
            Grid.SetRow(CurrentControlsPanel, 0);
            Grid.SetColumn(CurrentControlsPanel, 2);
            Grid.SetColumnSpan(CurrentControlsPanel, 1);
            CurrentControlsPanel.HorizontalAlignment = HorizontalAlignment.Right;
            CurrentButtonsColumn.Width = GridLength.Auto;
            CurrentVolumeColumn.Width = GridLength.Auto;
            Grid.SetRow(CurrentActionButtons, 0);
            Grid.SetColumn(CurrentActionButtons, 0);
            CurrentActionButtons.HorizontalAlignment = HorizontalAlignment.Right;
            Grid.SetRow(CurrentVolumePanel, 1);
            Grid.SetColumn(CurrentVolumePanel, 0);
            CurrentVolumePanel.Margin = new Thickness(0, 8, 0, 0);
            CurrentVolumePanel.HorizontalAlignment = HorizontalAlignment.Right;
        }
    }

    private void LibrarySectionsGrid_SizeChanged(object sender, SizeChangedEventArgs args)
    {
        if (closing) return;
        UpdateWallpaperGridLayout(VideosGrid);
    }

    private void WallpaperGrid_SizeChanged(object sender, SizeChangedEventArgs args)
    {
        if (closing || sender is not GridView grid) return;
        AttachGridScrollViewer(grid);
        UpdateWallpaperGridLayout(grid);
    }

    private void UpdateWallpaperGridLayout(GridView grid)
    {
        if (grid.Visibility != Visibility.Visible || grid.ItemsPanelRoot is not ItemsWrapGrid panel) return;
        var viewportWidth = videosScrollViewer is { ViewportWidth: > 0 } ? videosScrollViewer.ViewportWidth : grid.ActualWidth;
        if (viewportWidth <= 0) viewportWidth = LibrarySectionsGrid.ActualWidth;
        if (viewportWidth <= 0) return;
        var (columns, itemWidth) = CalculateWallpaperGridMetrics(viewportWidth);
        if (double.IsNaN(panel.ItemWidth) || Math.Abs(panel.ItemWidth - itemWidth) > 0.5)
            panel.ItemWidth = itemWidth;
        if (panel.MaximumRowsOrColumns != columns)
            panel.MaximumRowsOrColumns = columns;
    }

    private void AttachGridScrollViewer(GridView grid)
    {
        if (videosScrollViewer is not null) return;
        var scroller = FindDescendant<ScrollViewer>(grid);
        if (scroller is null) return;
        videosScrollViewer = scroller;
        scroller.SizeChanged += (_, _) =>
        {
            if (!closing) UpdateWallpaperGridLayout(grid);
        };
        scroller.ViewChanged += (_, args) =>
        {
            if (closing || args.IsIntermediate || LibraryPage.Visibility != Visibility.Visible) return;
            QueueVisibleUnloadedThumbnails(grid, videos);
        };
    }

    private void QueueVisibleUnloadedThumbnails(GridView grid, ObservableCollection<VideoItem> items)
    {
        if (grid.Visibility != Visibility.Visible || grid.ItemsPanelRoot is not ItemsWrapGrid panel || panel.FirstVisibleIndex < 0)
            return;
        for (var index = panel.FirstVisibleIndex; index <= panel.LastVisibleIndex && index < items.Count; ++index)
        {
            var item = items[index];
            if (item.Thumbnail is null && grid.ContainerFromIndex(index) is SelectorItem container)
                _ = LoadItemThumbnailAsync(item, container);
        }
    }

    private static T? FindDescendant<T>(DependencyObject root) where T : DependencyObject
    {
        var count = VisualTreeHelper.GetChildrenCount(root);
        for (var i = 0; i < count; ++i)
        {
            var child = VisualTreeHelper.GetChild(root, i);
            if (child is T match) return match;
            var nested = FindDescendant<T>(child);
            if (nested is not null) return nested;
        }
        return null;
    }

    private static void UpdateLibrarySection(GridView grid, ObservableCollection<VideoItem> items,
        List<VideoItem> matches, TextBlock emptyState, string emptyMessage)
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
        if (closing || VideosGrid is null) return;
        var wasUpdating = updating;
        updating = true;
        try { UpdateLibraryView(); }
        finally { updating = wasUpdating; }
        _ = LoadThumbnailsAsync();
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

    private void WallpaperGrid_Loaded(object sender, RoutedEventArgs args)
    {
        if (sender is GridView grid)
        {
            AttachGridScrollViewer(grid);
            UpdateWallpaperGridLayout(grid);
        }
        _ = LoadThumbnailsAsync();
    }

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
                    LibraryPage.Visibility == Visibility.Visible && videos.Contains(item) &&
                    ReferenceEquals(container.Content, item)));
            if (closing) return;
            if (item.IsMissing) UpdateRepairPathsButton();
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
        if (VideosGrid.Visibility != Visibility.Visible || VideosGrid.ItemsPanelRoot is not ItemsWrapGrid panel)
            return false;
        var first = panel.FirstCacheIndex >= 0 ? panel.FirstCacheIndex : panel.FirstVisibleIndex;
        var last = panel.LastCacheIndex >= 0 ? panel.LastCacheIndex : panel.LastVisibleIndex;
        if (first < 0 || last < first) return false;
        var index = videos.IndexOf(item);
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

    private FileOpenPicker CreateWallpaperPicker()
    {
        var picker = new FileOpenPicker();
        WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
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
            var added = state.Videos
                .Where(candidate => !beforeVideos.Contains(candidate))
                .ToArray();
            if (added.Length == 1)
            {
                var target = added[0];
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

        var replacement = await CreateWallpaperPicker().PickSingleFileAsync();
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
            var properties = await file.Properties.GetVideoPropertiesAsync();
            if (properties.Width > 0 && properties.Height > 0) details += $"\n画面尺寸：{properties.Width} × {properties.Height}";
            if (properties.Duration > TimeSpan.Zero) details += $"\n时长：{properties.Duration:g}";
        }
        catch (Exception) { /* The file may have unreadable metadata. */ }
        if (closing || dialogOpen) return;
        dialogOpen = true;
        try
        {
            await new ContentDialog
            {
                XamlRoot = Root.XamlRoot,
                RequestedTheme = Root.RequestedTheme,
                Title = Path.GetFileName(video),
                Content = new TextBlock { Text = details, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true },
                CloseButtonText = "关闭"
            }.ShowAsync();
        }
        finally { dialogOpen = false; }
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
        else if (entry.IsFolder) await ConfirmAndRemoveFolderAsync(entry);
        else if (FindItem(entry.Path) is { } item) await RemoveWallpaperAsync(item);
        else await SendAsync("remove", entry.Path);
    }

    internal static string BuildRemoveFolderMessage(SourceEntry entry)
    {
        var summary = entry.IsAvailable && !string.IsNullOrWhiteSpace(entry.Detail)
            ? $"（{entry.Detail}）"
            : "";
        return $"确定要从壁纸来源中移除该文件夹{summary}吗？\n\n{entry.Path}\n\n移除后会清除该文件夹内壁纸的置顶、收藏、适配、声音和倍速设置，不会删除磁盘上的原文件。";
    }

    private async Task ConfirmAndRemoveFolderAsync(SourceEntry entry)
    {
        if (closing || dialogOpen) return;
        var dialog = new ContentDialog
        {
            XamlRoot = Root.XamlRoot,
            RequestedTheme = Root.RequestedTheme,
            Title = "移除壁纸文件夹",
            Content = new TextBlock
            {
                Text = BuildRemoveFolderMessage(entry),
                TextWrapping = TextWrapping.Wrap,
                IsTextSelectionEnabled = true
            },
            PrimaryButtonText = "移除",
            CloseButtonText = "取消",
            DefaultButton = ContentDialogButton.Close
        };
        ContentDialogResult result;
        dialogOpen = true;
        try { result = await dialog.ShowAsync(); }
        finally { dialogOpen = false; }
        if (result == ContentDialogResult.Primary && !closing)
        {
            await SendAsync("remove-folder", entry.Path);
            if (!closing && state.Error.Length == 0)
                ShowImportMessage("已移除壁纸文件夹", entry.Path, InfoBarSeverity.Informational, autoClose: true);
        }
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
        if (internalReorderDragging)
        {
            if (!args.Handled) HandleReorderDragOver(args);
            return;
        }
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        dragLeaveTimer.Stop();
        args.AcceptedOperation = DataPackageOperation.Copy;
        args.DragUIOverride.Caption = "导入壁纸或文件夹";
        if (DropOverlay.Visibility != Visibility.Visible)
            DropOverlay.Visibility = Visibility.Visible;
        args.Handled = true;
    }

    private void Window_DragLeave(object sender, DragEventArgs args)
    {
        if (internalReorderDragging)
        {
            var leavePos = args.GetPosition(Root);
            if (leavePos.X <= 2 || leavePos.Y <= 2 || leavePos.X >= Root.ActualWidth - 2 || leavePos.Y >= Root.ActualHeight - 2)
            {
                dropTargetItem?.SetDropIndicator(0);
                dropTargetItem = null;
            }
            return;
        }
        if (DropOverlay.Visibility != Visibility.Visible) return;
        var pos = args.GetPosition(Root);
        if (pos.X <= 2 || pos.Y <= 2 || pos.X >= Root.ActualWidth - 2 || pos.Y >= Root.ActualHeight - 2)
        {
            dragLeaveTimer.Stop();
            DropOverlay.Visibility = Visibility.Collapsed;
        }
        else
        {
            dragLeaveTimer.Stop();
            dragLeaveTimer.Start();
        }
    }

    private async void Window_Drop(object sender, DragEventArgs args)
    {
        if (internalReorderDragging)
        {
            if (!args.Handled) await HandleReorderDropAsync(args);
            return;
        }
        dragLeaveTimer.Stop();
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
                !VideoExtensions.Contains(file.FileType, StringComparer.OrdinalIgnoreCase)) ++unsupported;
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
        if (item is null || VideosGrid.Visibility != Visibility.Visible) return;
        VideosGrid.SelectedItem = item;
        VideosGrid.ScrollIntoView(item, ScrollIntoViewAlignment.Leading);
    }

    private async Task RemoveWallpaperAsync(VideoItem item)
    {
        var savedPath = item.Path;
        var savedFit = item.Fit;
        var savedMuted = item.Muted;
        var savedVolume = item.Volume;
        var savedSpeed = item.Speed;
        var savedPinned = item.Pinned;
        var savedFavorite = item.Favorite;
        var wasActive = string.Equals(state.Active, savedPath, StringComparison.OrdinalIgnoreCase);
        await SendAsync("remove", savedPath);
        if (closing) return;
        var wasExcluded = state.Excluded.Contains(savedPath, StringComparer.OrdinalIgnoreCase);
        var title = wasActive ? $"已移除当前壁纸「{item.Name}」" : $"已从壁纸库移除「{item.Name}」";
        ShowImportMessage(title, "不会删除原文件。", InfoBarSeverity.Informational,
            autoClose: true, seconds: 8, actionText: "撤销",
            action: () => _ = UndoRemoveAsync(savedPath, savedFit, savedMuted, savedVolume, savedSpeed, savedPinned, savedFavorite, wasActive, wasExcluded));
    }

    private async Task UndoRemoveAsync(string path, int fit, bool muted, int volume, int speed, bool pinned, bool favorite, bool wasActive, bool wasExcluded)
    {
        try
        {
            var wasEmpty = state.Videos.Length == 0;
            if (wasExcluded)
                ApplyState(await core.SendAsync("restore-excluded", path));
            else
                ApplyState(await core.SendAsync("import", path));
            if (fit != 0) ApplyState(await core.SendAsync("video-fit", path, fit.ToString()));
            if (!muted || volume != 100)
                ApplyState(await core.SendAsync("video-audio", path, muted ? "1" : "0", volume.ToString()));
            if (speed != 100)
                ApplyState(await core.SendAsync("video-speed", path, speed.ToString()));
            if (pinned)
                ApplyState(await core.SendAsync("video-pin", path, "1"));
            if (favorite)
                ApplyState(await core.SendAsync("video-favorite", path, "1"));
            if (wasActive)
            {
                if (!string.Equals(DisplayedWallpaperPath, path, StringComparison.OrdinalIgnoreCase))
                    ApplyState(await core.SendAsync("apply", path));
            }
            else if (wasEmpty && !wasExcluded &&
                string.Equals(DisplayedWallpaperPath, path, StringComparison.OrdinalIgnoreCase))
            {
                ApplyState(await core.SendAsync("stop"));
            }
        }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }

    private VideoItem? FindItem(string path) => library
        .FirstOrDefault(item => string.Equals(item.Path, path, StringComparison.OrdinalIgnoreCase));

    private VideoItem? SelectedWallpaper => VideosGrid.SelectedItem as VideoItem;

    private void SelectWallpaperItem(VideoItem video)
    {
        if (videos.Contains(video)) VideosGrid.SelectedItem = video;
    }

    private void UpdateApplyButton()
    {
        ApplySelectedButton.IsEnabled = SelectedWallpaper is { } item &&
            !string.Equals(item.Path, state.PendingVideo, StringComparison.OrdinalIgnoreCase);
    }

    private void Wallpaper_SelectionChanged(object sender, SelectionChangedEventArgs args)
    {
        if (updating || VideosGrid is null) return;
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
    private async void NextWallpaper_Click(object sender, RoutedEventArgs args) => await SendAsync("next-wallpaper");

    internal static int ResolveSlideshowIntervalIndex(int minutes)
    {
        if (minutes <= 0) return 0;
        var exact = Array.IndexOf(SlideshowIntervalPresets, minutes);
        if (exact >= 0) return exact;
        var bestIndex = 1;
        var bestDistance = Math.Abs(SlideshowIntervalPresets[1] - minutes);
        for (var i = 2; i < SlideshowIntervalPresets.Length; ++i)
        {
            var distance = Math.Abs(SlideshowIntervalPresets[i] - minutes);
            if (distance < bestDistance)
            {
                bestDistance = distance;
                bestIndex = i;
            }
        }
        return bestIndex;
    }

    internal static bool CanSwitchNextWallpaper(CoreState next, string displayedWallpaper) =>
        next.Videos.Length > 1 || (next.Videos.Length == 1 &&
            !string.Equals(next.Videos[0], displayedWallpaper, StringComparison.OrdinalIgnoreCase));
    private string DisplayedWallpaperPath => state.PendingVideo.Length != 0 ? state.PendingVideo : state.Active;
    internal static ElementTheme ResolveAppTheme(int theme) => theme switch
    {
        1 => ElementTheme.Light,
        2 => ElementTheme.Dark,
        _ => ElementTheme.Default
    };

    private void ApplyTheme(int theme)
    {
        var resolved = ResolveAppTheme(theme);
        if (Root.RequestedTheme != resolved) Root.RequestedTheme = resolved;
        UpdateCaptionColors();
    }

    internal static int CountMissingTargets(CoreState next, IEnumerable<VideoItem> items)
    {
        var missingVideos = items.Count(item => item.IsMissing);
        var unavailableFolders = next.Folders.Count(folder => !folder.Available);
        var total = missingVideos + unavailableFolders;
        if (total == 0 && next.ErrorVideoMissing) total = 1;
        return total;
    }

    internal bool IsRepairPathsHighlighted => RepairPathsIcon.Visibility == Visibility.Visible;

    private void UpdateRepairPathsButton()
    {
        RepairPathsButton.IsEnabled = !repairingPaths &&
            (state.StandaloneFiles.Length > 0 || state.Videos.Length > 0 || state.Folders.Length > 0);
        var missing = CountMissingTargets(state, library);
        var highlight = missing > 0;
        var style = highlight
            ? Root.Resources["RepairHighlightButtonStyle"] as Style
            : Application.Current.Resources["DefaultButtonStyle"] as Style;
        if (style is not null && !ReferenceEquals(RepairPathsButton.Style, style))
            RepairPathsButton.Style = style;
        RepairPathsIcon.Visibility = highlight ? Visibility.Visible : Visibility.Collapsed;
        RepairPathsLabel.Text = highlight ? $"修复路径 ({missing})" : "修复路径";
        ToolTipService.SetToolTip(RepairPathsButton, highlight
            ? $"发现 {missing} 项缺失壁纸或不可用目录，点击修复路径"
            : "刷新壁纸路径并自动找回改名或移动的壁纸");
    }

    private void UpdateVolumeReadout(bool muted, int volume, bool mutedByOtherAudio = false)
    {
        CurrentVolumeLabel.Text = $"{volume}%";
        CurrentMuteIcon.Glyph = muted || volume == 0 ? "\uE74F" : "\uE767";
        var tooltip = mutedByOtherAudio
            ? "已因其他应用发声自动静音（点击改为手动静音）"
            : muted || volume == 0 ? "恢复声音" : "静音播放";
        ToolTipService.SetToolTip(CurrentMuteButton, tooltip);
    }

    internal static bool ShouldDeferVolumeCommit(bool pointerDown, bool currentMuted, int currentVolume, int targetVolume)
    {
        if (!pointerDown) return false;
        var currentAudioEnabled = !currentMuted && currentVolume > 0;
        var targetAudioEnabled = targetVolume > 0;
        return currentAudioEnabled != targetAudioEnabled;
    }

    private async void CurrentMute_Click(object sender, RoutedEventArgs args)
    {
        var path = DisplayedWallpaperPath;
        if (path.Length == 0) return;
        volumeCommitTimer.Stop();
        volumeDragActive = false;
        volumePointerDown = false;
        volumeCommitPending = false;
        volumeFinalCommitRequested = false;
        pendingVolumePath = "";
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
    private void CurrentVolumeSlider_PointerPressed(object sender, PointerRoutedEventArgs args)
    {
        if (!closing) volumePointerDown = true;
    }
    private void CurrentVolumeSlider_PointerReleased(object sender, PointerRoutedEventArgs args)
    {
        volumePointerDown = false;
        volumeCommitTimer.Stop();
        RequestVolumeCommit(finalCommit: true);
    }
    private void CurrentVolumeSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs args)
    {
        if (updating || closing || CurrentVolumeLabel is null) return;
        var path = DisplayedWallpaperPath;
        if (path.Length == 0) return;
        var volume = Math.Clamp((int)Math.Round(args.NewValue), 0, 100);
        volumeDragActive = true;
        volumeFinalCommitRequested = false;
        lastVolumeInputAt = DateTimeOffset.UtcNow;
        pendingVolumePath = path;
        pendingVolumeValue = volume;
        UpdateVolumeReadout(volume == 0, volume);
        volumeCommitTimer.Stop();
        volumeCommitTimer.Start();
    }
    private void CurrentVolumeSlider_PointerCaptureLost(object sender, PointerRoutedEventArgs args)
    {
        volumePointerDown = false;
        volumeCommitTimer.Stop();
        RequestVolumeCommit(finalCommit: true);
    }
    private void CurrentVolumeSlider_KeyUp(object sender, KeyRoutedEventArgs args)
    {
        volumePointerDown = false;
        volumeCommitTimer.Stop();
        RequestVolumeCommit(finalCommit: true);
    }
    private void RequestVolumeCommit(bool finalCommit)
    {
        if (!volumeDragActive) return;
        if (finalCommit) volumeFinalCommitRequested = true;
        volumeCommitPending = true;
        if (!volumeCommitRunning) _ = ProcessVolumeCommitQueueAsync();
    }
    private async Task ProcessVolumeCommitQueueAsync()
    {
        volumeCommitRunning = true;
        try
        {
            while (volumeCommitPending && !closing)
            {
                volumeCommitPending = false;
                var isFinal = volumeFinalCommitRequested && !volumePointerDown;
                var path = pendingVolumePath;
                var volume = pendingVolumeValue;
                var inputAt = lastVolumeInputAt;
                if (path.Length == 0)
                {
                    if (isFinal) { volumeDragActive = false; volumeFinalCommitRequested = false; pendingVolumePath = ""; }
                    continue;
                }
                if (ShouldDeferVolumeCommit(volumePointerDown && !isFinal, state.Muted, state.Volume, volume))
                    continue;
                var targetMuted = volume > 0 ? false : state.Muted;
                if (volume != state.Volume || targetMuted != state.Muted)
                    await SendAsync("video-audio", path, targetMuted ? "1" : "0", volume.ToString());
                if (isFinal && lastVolumeInputAt == inputAt && !volumePointerDown && !volumeCommitPending)
                {
                    volumeDragActive = false;
                    volumeFinalCommitRequested = false;
                    pendingVolumePath = "";
                }
            }
        }
        finally { volumeCommitRunning = false; }
    }
    private async void Coverage_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && CoverageSelector.SelectedIndex >= 0) await SendAsync("coverage", CoverageSelector.SelectedIndex.ToString()); }
    private async void BatteryPolicy_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && BatteryPolicySelector.SelectedIndex >= 0) await SendAsync("battery-policy", BatteryPolicySelector.SelectedIndex.ToString()); }
    private async void Slideshow_SelectionChanged(object sender, SelectionChangedEventArgs args)
    {
        if (updating || closing || SlideshowIntervalSelector.SelectedIndex < 0) return;
        var interval = SlideshowIntervalPresets[Math.Clamp(SlideshowIntervalSelector.SelectedIndex, 0, SlideshowIntervalPresets.Length - 1)];
        var mode = Math.Clamp(SlideshowModeSelector.SelectedIndex, 0, 1);
        SlideshowOptionsPanel.Visibility = interval > 0 ? Visibility.Visible : Visibility.Collapsed;
        await SendAsync("slideshow", interval.ToString(), mode.ToString());
    }
    private async void MuteOtherAudio_Toggled(object sender, RoutedEventArgs args) { if (!updating) await SendAsync("mute-other-audio", MuteOtherAudioToggle.IsOn ? "1" : "0"); }
    private async void Theme_SelectionChanged(object sender, SelectionChangedEventArgs args)
    {
        if (updating || closing || ThemeSelector.SelectedIndex < 0) return;
        var selected = Math.Clamp(ThemeSelector.SelectedIndex, 0, 2);
        themeApplied = true;
        ApplyTheme(selected);
        await SendAsync("theme", selected.ToString());
    }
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
