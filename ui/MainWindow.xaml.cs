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

namespace Wallpaper.UI;

public sealed partial class MainWindow : Window
{
    private readonly CoreClient core;
    private readonly List<VideoItem> library = [];
    private readonly ObservableCollection<VideoItem> images = [];
    private readonly ObservableCollection<VideoItem> videos = [];
    private readonly DispatcherTimer timer = new() { Interval = TimeSpan.FromSeconds(1) };
    private readonly DispatcherTimer volumeCommitTimer = new() { Interval = TimeSpan.FromMilliseconds(200) };
    private CoreState state = new();
    private bool updating, refreshing, closing, pausedByMinimize, draggingVolume;
    private bool showingCoreError, errorVideoMissing;
    private string pendingVolumePath = "";
    private int pendingVolumeValue = 100;
    private string errorVideo = "";
    private readonly ThumbnailWorkQueue thumbnailWork = new(2);
    private readonly CancellationTokenSource thumbnailLifetime = new();
    private readonly List<VideoItem> cachedThumbnails = [];
    private string thumbnailPath = "";
    private static readonly string[] VideoExtensions = [".mp4", ".m4v", ".mov", ".mkv", ".wmv", ".avi", ".webm"];
    private const int DefaultWindowWidth = 1160, DefaultWindowHeight = 800, MaxCachedThumbnails = 36;
    public string VersionLabel => CoreClient.ExpectedVersion;

    internal MainWindow(UiTestOptions? test = null)
    {
        InitializeComponent();
        AppWindow.SetIcon(Path.Combine(AppContext.BaseDirectory, "WinWallpaper.ico"));
        Root.AddHandler(UIElement.DragOverEvent, new DragEventHandler(Window_DragOver), handledEventsToo: true);
        Root.AddHandler(UIElement.DropEvent, new DragEventHandler(Window_Drop), handledEventsToo: true);
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(TitleBar);
        Root.ActualThemeChanged += (_, _) => UpdateCaptionColors();
        UpdateCaptionColors();
        var area = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        var width = Math.Min(DefaultWindowWidth, area.Width - 48);
        var height = Math.Min(DefaultWindowHeight, area.Height - 48);
        AppWindow.MoveAndResize(new RectInt32(area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2, width, height));
        if (AppWindow.Presenter is OverlappedPresenter presenter) presenter.IsMaximizable = true;
        AppWindow.Changed += Window_Changed;
        core = new CoreClient(test?.DataDirectory);
        ImagesGrid.ItemsSource = images;
        VideosGrid.ItemsSource = videos;
        timer.Tick += async (_, _) => await RefreshAsync();
        volumeCommitTimer.Tick += async (_, _) => { volumeCommitTimer.Stop(); await CommitPendingVolumeAsync(); };
        if (test?.PackageOnly != true) Root.Loaded += async (_, _) =>
        {
            if (test is not null) { Title = "WinWallpaper · 界面测试"; await RunUiTestsAsync(test); }
            else { await RefreshAsync(); if (!closing) timer.Start(); }
        };
        Closed += (_, _) => { closing = true; pausedByMinimize = false; timer.Stop(); volumeCommitTimer.Stop(); thumbnailLifetime.Cancel(); Application.Current.Exit(); };
    }

    private void Window_Changed(AppWindow sender, AppWindowChangedEventArgs args)
    {
        if (!args.DidPresenterChange || closing || sender.Presenter is not OverlappedPresenter presenter) return;
        if (presenter.State == OverlappedPresenterState.Minimized)
        {
            if (timer.IsEnabled) { timer.Stop(); pausedByMinimize = true; }
        }
        else if (pausedByMinimize)
        {
            pausedByMinimize = false;
            timer.Start();
            _ = RefreshAsync();
        }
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
    }

    private async Task RefreshAsync()
    {
        if (refreshing || closing) return;
        refreshing = true;
        try { ApplyState(await core.ReadAsync()); }
        catch (CoreDisconnectedException error) { timer.Stop(); ShowError(error.Message); }
        catch (Exception error) { ShowError(error.Message); }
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
            CurrentVolumePanel.Visibility = hasWallpaper && !displayingImage ? Visibility.Visible : Visibility.Collapsed;
            CurrentMuteButton.IsEnabled = next.Running && hasWallpaper && !displayingImage;
            CurrentVolumeSlider.IsEnabled = next.Running && hasWallpaper && !displayingImage;
            if (!draggingVolume)
            {
                var volume = Math.Clamp(next.Volume, 0, 100);
                CurrentVolumeSlider.Value = volume;
                UpdateVolumeReadout(next.Muted, volume);
            }
            CurrentPlaceholder.Glyph = displayingImage ? "\uEB9F" : "\uE714";
            PauseLabel.Text = next.ManualPaused ? "恢复" : "暂停";
            PauseIcon.Glyph = next.ManualPaused ? "\uE768" : "\uE769";
            CoverageSelector.SelectedIndex = !next.PauseFullscreen ? 0 : next.ReleaseOnCover ? 2 : 1;
            StartupToggle.IsOn = next.Startup;
            StartupUpdateButton.Visibility = next.StartupNeedsUpdate ? Visibility.Visible : Visibility.Collapsed;
            if (next.Error != previous.Error || next.ErrorVideo != previous.ErrorVideo || next.ErrorVideoMissing != previous.ErrorVideoMissing)
            {
                if (next.Error.Length > 0) ShowCoreError(next);
                else if (showingCoreError) ErrorBar.IsOpen = false;
            }
            var libraryChanged = UpdateLibraryItems(next);
            if (libraryChanged) UpdateLibraryView();
            else UpdateApplyButton();
            RepairPathsButton.IsEnabled = !repairingPaths && next.Videos.Length > 0;
            if (!string.Equals(thumbnailPath, displayedWallpaper, StringComparison.OrdinalIgnoreCase))
            {
                thumbnailPath = displayedWallpaper;
                CurrentThumbnail.Source = null;
                CurrentPlaceholder.Visibility = Visibility.Visible;
                _ = UpdateCurrentThumbnailAsync();
            }
        }
        finally { updating = false; }
    }

    private bool UpdateLibraryItems(CoreState next)
    {
        var changed = false;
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
        var settings = next.VideoSettings;
        for (var index = 0; index < library.Count; ++index)
        {
            library[index].SetPreferences(index < settings.Length ? settings[index] : new WallpaperPreferences());
            library[index].SetActive(string.Equals(library[index].Path, next.Active, StringComparison.OrdinalIgnoreCase));
        }
        return changed;
    }

    private void UpdateLibraryView()
    {
        var query = WallpaperSearch.Text.Trim();
        var matchingImages = new List<VideoItem>();
        var matchingVideos = new List<VideoItem>();
        foreach (var item in library)
        {
            if (item.FileName.Contains(query, StringComparison.OrdinalIgnoreCase))
                (item.IsImage ? matchingImages : matchingVideos).Add(item);
        }
        UpdateLibrarySection(ImagesGrid, images, matchingImages, ImagesEmptyState, ImagesRow,
            query.Length == 0 ? "尚未导入图片" : "没有匹配的图片");
        UpdateLibrarySection(VideosGrid, videos, matchingVideos, EmptyState, VideosRow,
            query.Length == 0 ? "尚未导入视频" : "没有匹配的视频");
        ImageCount.Text = $"{images.Count} 张图片";
        VideoCount.Text = $"{videos.Count} 个视频";
        UpdateApplyButton();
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

    private void WallpaperSearch_TextChanged(object sender, TextChangedEventArgs args)
    {
        if (closing || ImagesGrid is null || VideosGrid is null) return;
        var wasUpdating = updating;
        updating = true;
        try { UpdateLibraryView(); }
        finally { updating = wasUpdating; }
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
        try { ApplyState(await core.SendAsync(command, arguments)); }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }
    private void ShowCoreError(CoreState next, string? message = null) =>
        ShowError(message ?? next.Error, next.ErrorVideo, next.ErrorVideoMissing, fromCore: true);

    private void ShowError(string message, string video = "", bool missing = false, bool fromCore = false)
    {
        if (closing) return;
        showingCoreError = fromCore;
        errorVideo = video;
        errorVideoMissing = missing;
        ErrorBar.Title = video.Length == 0 ? "" : Path.GetFileName(video);
        ErrorBar.Message = message;
        ErrorActionButton.Visibility = video.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        ErrorActionButton.Content = missing ? "重新定位" : "查看文件信息";
        ErrorBar.IsOpen = true;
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

    private async void ErrorAction_Click(object sender, RoutedEventArgs args)
    {
        var video = errorVideo;
        var missing = errorVideoMissing;
        ErrorActionButton.IsEnabled = false;
        try
        {
            if (missing)
            {
                var replacement = await CreateWallpaperPicker(video).PickSingleFileAsync();
                if (!closing && replacement is not null)
                {
                    if (string.IsNullOrEmpty(replacement.Path)) ShowError("选定的文件不可用，请重新选择。", video, missing);
                    else await SendAsync("relocate", video, replacement.Path);
                }
            }
            else
            {
                var details = $"路径：{video}\n文件格式：{Path.GetExtension(video).TrimStart('.').ToUpperInvariant()}";
                try
                {
                    var file = await StorageFile.GetFileFromPathAsync(video);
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
        }
        catch (Exception error) { ShowError(error.Message, video, missing); }
        finally { ErrorActionButton.IsEnabled = true; }
    }

    private async void Import_Click(object sender, RoutedEventArgs args)
    {
        try
        {
            var files = await CreateWallpaperPicker().PickMultipleFilesAsync();
            if (!closing && files.Count > 0) await ImportAsync(SelectImportPaths(files));
        }
        catch (Exception error) { ShowError(error.Message); }
    }
    private void Window_DragOver(object sender, DragEventArgs args)
    {
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        args.AcceptedOperation = DataPackageOperation.Copy;
        args.DragUIOverride.Caption = "导入壁纸";
        args.Handled = true;
    }

    private async void Window_Drop(object sender, DragEventArgs args)
    {
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        args.Handled = true;
        args.AcceptedOperation = DataPackageOperation.None;
        var deferral = args.GetDeferral();
        ImportSelection selection;
        try
        {
            selection = SelectImportPaths(await args.DataView.GetStorageItemsAsync());
            if (closing) return;
            if (selection.Paths.Length > 0) args.AcceptedOperation = DataPackageOperation.Copy;
        }
        catch (Exception error)
        {
            ShowError(error.Message);
            return;
        }
        finally { deferral.Complete(); }
        await ImportAsync(selection);
    }

    private sealed record ImportSelection(string[] Paths, int Folders, int Unsupported, int Unavailable, int OverLimit);

    private static ImportSelection SelectImportPaths(IEnumerable<IStorageItem> items)
    {
        var paths = new List<string>();
        int folders = 0, unsupported = 0, unavailable = 0, overLimit = 0;
        foreach (var item in items)
        {
            if (item.IsOfType(StorageItemTypes.Folder)) ++folders;
            else if (item is not StorageFile file ||
                (!VideoItem.IsImagePath(file.Name) && !VideoExtensions.Contains(file.FileType, StringComparer.OrdinalIgnoreCase))) ++unsupported;
            else if (string.IsNullOrEmpty(file.Path) || !Path.IsPathFullyQualified(file.Path) || file.Path.Length > 32767 ||
                file.Path.Any(char.IsControl)) ++unavailable;
            else if (paths.Count == CoreClient.MaxVideos) ++overLimit;
            else paths.Add(file.Path);
        }
        return new(paths.ToArray(), folders, unsupported, unavailable, overLimit);
    }

    private async Task ImportAsync(ImportSelection selection)
    {
        try
        {
            var report = new ImportReport();
            if (selection.Paths.Length > 0)
            {
                var next = await core.SendAsync("import", selection.Paths);
                ApplyState(next);
                report = next.Import;
            }
            if (closing) return;
            var reasons = new List<string>();
            var skipped = 0;
            void AddReason(string label, int count)
            {
                if (count == 0) return;
                skipped += count;
                reasons.Add($"{label} {count} 个");
            }
            AddReason("文件夹", selection.Folders);
            AddReason("格式不支持或路径无效", selection.Unsupported + report.Invalid);
            AddReason("文件不可用", selection.Unavailable + report.Unavailable);
            AddReason("已在壁纸库中", report.Duplicate);
            AddReason("壁纸库已满", report.Full);
            AddReason("超过单批 100 个文件的上限", selection.OverLimit);
            ImportBar.Title = skipped == 0 ? $"已导入 {report.Added} 个文件" : $"已导入 {report.Added} 个，跳过 {skipped} 个";
            ImportBar.Message = string.Join("，", reasons);
            ImportBar.Severity = skipped == 0 ? InfoBarSeverity.Success : InfoBarSeverity.Warning;
            ImportBar.IsOpen = true;
        }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }

    private VideoItem? FindItem(string path) => library
        .FirstOrDefault(item => string.Equals(item.Path, path, StringComparison.OrdinalIgnoreCase));

    private VideoItem? SelectedWallpaper => (ImagesGrid.SelectedItem ?? VideosGrid.SelectedItem) as VideoItem;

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

    private async void ApplySelected_Click(object sender, RoutedEventArgs args)
    {
        if (SelectedWallpaper is { } item) await SendAsync("apply", item.Path);
    }
    private async void ApplyItem_Click(object sender, RoutedEventArgs args) { if (sender is MenuFlyoutItem { Tag: string path }) await SendAsync("apply", path); }
    private async void RemoveItem_Click(object sender, RoutedEventArgs args) { if (sender is MenuFlyoutItem { Tag: string path }) await SendAsync("remove", path); }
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
        if (state.Muted || state.Volume == 0)
        {
            if (state.Volume == 0) await SendAsync("video-volume", path, "100");
            if (state.Muted) await SendAsync("video-mute", path, "0");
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
        pendingVolumePath = path;
        pendingVolumeValue = volume;
        UpdateVolumeReadout(volume == 0 ? true : state.Muted, volume);
        volumeCommitTimer.Stop();
        volumeCommitTimer.Start();
    }
    private async void CurrentVolumeSlider_PointerCaptureLost(object sender, PointerRoutedEventArgs args)
    {
        volumeCommitTimer.Stop();
        await CommitPendingVolumeAsync();
    }
    private async void CurrentVolumeSlider_KeyUp(object sender, KeyRoutedEventArgs args)
    {
        volumeCommitTimer.Stop();
        await CommitPendingVolumeAsync();
    }
    private async Task CommitPendingVolumeAsync()
    {
        if (!draggingVolume) return;
        draggingVolume = false;
        var path = pendingVolumePath;
        var volume = pendingVolumeValue;
        pendingVolumePath = "";
        if (closing || path.Length == 0 || VideoItem.IsImagePath(path)) return;
        if (volume != state.Volume)
            await SendAsync("video-volume", path, volume.ToString());
        if (volume > 0 && state.Muted)
            await SendAsync("video-mute", path, "0");
    }
    private async void Coverage_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && CoverageSelector.SelectedIndex >= 0) await SendAsync("coverage", CoverageSelector.SelectedIndex.ToString()); }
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
        if (page == "library") _ = LoadThumbnailsAsync();
    }
}
